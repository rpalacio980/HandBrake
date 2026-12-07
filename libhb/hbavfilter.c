/* hbavfilter.c

   Copyright (c) 2003-2026 HandBrake Team
   This file is part of the HandBrake source code
   Homepage: <http://handbrake.fr/>.
   It may be used under the terms of the GNU General Public License v2.
   For full terms see the file COPYING file or visit http://www.gnu.org/licenses/gpl-2.0.html
 */

#include "handbrake/handbrake.h"
#include "handbrake/hbffmpeg.h"
#include "libavfilter/avfilter.h"
#include "libavfilter/buffersrc.h"
#include "libavfilter/buffersink.h"
#include "handbrake/hbavfilter.h"
#include "handbrake/avfilter_priv.h"
#include "handbrake/hwaccel.h"

//#define HB_DEBUG_GRAPH 1

struct hb_avfilter_graph_s
{
    AVFilterGraph    * avgraph;
    AVFilterContext  * input;
    AVFilterContext  * output;
    char             * settings;
    AVFrame          * frame;
    AVRational         out_time_base;
    AVRational         in_time_base;

    // Duplicate input reuse (stateless, one-in/one-out graphs only)
    int                dedup;
    int                dedup_expect;
    int64_t            dedup_in_pts;
    int64_t            dedup_in_duration;
    AVFrame          * dedup_last_in;
    AVFrame          * dedup_last_out;
    AVFrame          * dedup_pending;

    int                in_samplerate;
    int                out_samplerate;
    AVChannelLayout    in_ch_layout;
    AVChannelLayout    out_ch_layout;

    hb_job_t         * job;
};

hb_avfilter_graph_t *
hb_avfilter_graph_init(hb_value_t * settings, hb_filter_init_t * init)
{
    hb_avfilter_graph_t   * graph;
    AVFilterInOut         * in = NULL, * out = NULL;
    AVBufferSrcParameters * par = NULL;
    char                  * filter_args;
    int                     result;

    graph = calloc(1, sizeof(hb_avfilter_graph_t));
    if (graph == NULL)
    {
        return NULL;
    }

    graph->settings = hb_filter_settings_string(HB_FILTER_AVFILTER, settings);
    if (graph->settings == NULL)
    {
        hb_error("hb_avfilter_graph_init: no filter settings specified");
        goto fail;
    }

    graph->job = init->job;
    graph->avgraph = avfilter_graph_alloc();
    if (graph->avgraph == NULL)
    {
        hb_error("hb_avfilter_graph_init: avfilter_graph_alloc failed");
        goto fail;
    }

#if HB_DEBUG_GRAPH
    avfilter_graph_set_auto_convert(graph->avgraph, AVFILTER_AUTO_CONVERT_NONE);
#endif

    // Build filter input
    if (init->hw_pix_fmt != AV_PIX_FMT_NONE)
    {
        par = av_buffersrc_parameters_alloc();
        par->format = init->hw_pix_fmt;
        if (init->hw_pix_fmt == AV_PIX_FMT_QSV)
        {
            // TODO: qsv_vpp changes time_base
            // adapt settings to hb pipeline
            par->frame_rate.num = init->time_base.den;
            par->frame_rate.den = init->time_base.num;
        }
        else
        {
            par->frame_rate.num = init->vrate.num;
            par->frame_rate.den = init->vrate.den;
        }
        par->width  = init->geometry.width;
        par->height = init->geometry.height;
        par->sample_aspect_ratio.num = init->geometry.par.num;
        par->sample_aspect_ratio.den = init->geometry.par.den;
        par->time_base.num = init->time_base.num;
        par->time_base.den = init->time_base.den;
        par->color_space = init->color_matrix;
        par->color_range = init->color_range;
        par->hw_frames_ctx = hb_hwaccel_init_hw_frames_ctx((AVBufferRef *)init->job->hw_device_ctx,
                                                           init->pix_fmt,
                                                           init->hw_pix_fmt,
                                                           par->width,
                                                           par->height,
                                                           0);
        if (!par->hw_frames_ctx)
        {
            hb_log("hb_avfilter_graph_init: failed to init hw frames ctx");
            goto fail;
        }
    }

    filter_args = hb_strdup_printf(
                    "width=%d:height=%d:pix_fmt=%d:sar=%d/%d:"
                    "colorspace=%d:range=%d:chroma_location=%d:"
                    "time_base=%d/%d:frame_rate=%d/%d",
                    init->geometry.width, init->geometry.height, init->pix_fmt,
                    init->geometry.par.num, init->geometry.par.den,
                    init->color_matrix, init->color_range, init->chroma_location,
                    init->time_base.num, init->time_base.den,
                    init->vrate.num, init->vrate.den);

    // buffer video source: the decoded frames from the decoder will be inserted here.
    result = avfilter_graph_create_filter(&graph->input, avfilter_get_by_name("buffer"), "in",
                                          filter_args, NULL, graph->avgraph);
    free(filter_args);
    if (result < 0)
    {
        hb_error("hb_avfilter_graph_init: failed to create buffer source filter");
        goto fail;
    }

    if (par)
    {
        result = av_buffersrc_parameters_set(graph->input, par);
        if (result < 0)
        {
            hb_error("hb_avfilter_graph_init: failed to set buffer source parameters");
            goto fail;
        }
    }

    // parse set settings and create the graph
    result = avfilter_graph_parse2(graph->avgraph, graph->settings, &in, &out);
    if (result < 0)
    {
        hb_error("hb_avfilter_graph_init: avfilter_graph_parse2 failed (%s)",
                 graph->settings);
        goto fail;
    }

    result = avfilter_link(graph->input, 0, in->filter_ctx, 0);
    if (result != 0)
    {
        hb_error("hb_avfilter_graph_init: failed to link buffer source filter");
        goto fail;
    }

    // buffer video sink: to terminate the filter chain.
    result = avfilter_graph_create_filter(&graph->output, avfilter_get_by_name("buffersink"), "out",
                                          NULL, NULL, graph->avgraph);
    if (result < 0)
    {
        hb_error("hb_avfilter_graph_init: failed to create buffer sink filter");
        goto fail;
    }

    result = avfilter_link(out->filter_ctx, 0, graph->output, 0);
    if (result != 0)
    {
        hb_error("hb_avfilter_graph_init: failed to link buffer sink filter");
        goto fail;
    }

    result = avfilter_graph_config(graph->avgraph, NULL);
    if (result < 0)
    {
        hb_error("hb_avfilter_graph_init: failed to configure filter graph");
        goto fail;
    }

#if HB_DEBUG_GRAPH
    char *dump = avfilter_graph_dump(graph->avgraph, NULL);
    hb_log("\n%s", dump);
    free(dump);
#endif

    graph->frame = av_frame_alloc();
    if (graph->frame == NULL)
    {
        hb_error("hb_avfilter_graph_init: failed to allocate frame filter");
        goto fail;
    }

    graph->out_time_base = graph->output->inputs[0]->time_base;
    graph->in_time_base.num = init->time_base.num;
    graph->in_time_base.den = init->time_base.den;

    if (par)
    {
        av_buffer_unref(&par->hw_frames_ctx);
    }
    av_free(par);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    return graph;

fail:
    if (par)
    {
        av_buffer_unref(&par->hw_frames_ctx);
    }
    av_free(par);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    hb_avfilter_graph_close(&graph);

    return NULL;
}

hb_avfilter_graph_t *
hb_avfilter_audio_graph_init(hb_value_t *settings, hb_filter_init_t *init)
{
    hb_avfilter_graph_t *graph;
    AVFilterInOut       *in = NULL, *out = NULL;
    char                *filter_args;
    char                *full_settings = NULL;
    int                  result;

    graph = calloc(1, sizeof(hb_avfilter_graph_t));
    if (graph == NULL)
    {
        return NULL;
    }

    graph->settings = hb_filter_settings_string(HB_FILTER_AVFILTER, settings);
    if (graph->settings == NULL)
    {
        hb_error("hb_audio_avfilter_graph_init: no filter settings specified");
        goto fail;
    }

    graph->avgraph = avfilter_graph_alloc();
    if (graph->avgraph == NULL)
    {
        hb_error("hb_audio_avfilter_graph_init: avfilter_graph_alloc failed");
        goto fail;
    }

    // Append aformat to ensure output matches what HB expects
    full_settings = hb_strdup_printf("%s,aformat=sample_fmts=flt:sample_rates=%d",
                                    graph->settings, init->samplerate);

    free(graph->settings);
    graph->settings = strdup(full_settings);


    // Build abuffer source filter args using AVChannelLayout API (FFmpeg 8+)
    char ch_layout_str[64];
    hb_layout_get_name(&init->ch_layout, ch_layout_str, sizeof(ch_layout_str));

    filter_args = hb_strdup_printf(
                                   "sample_rate=%d:sample_fmt=%s:channel_layout=%s"
                                   ":time_base=1/%d",
                                   init->samplerate, av_get_sample_fmt_name(init->sample_fmt),
                                   ch_layout_str, init->samplerate);

#if HB_DEBUG_GRAPH
    hb_log("hb_audio_avfilter_graph_init: abuffer args: %s", filter_args);
#endif

    result = avfilter_graph_create_filter(&graph->input,
                                           avfilter_get_by_name("abuffer"),
                                           "in", filter_args, NULL,
                                           graph->avgraph);
    free(filter_args);
    if (result < 0)
    {
        hb_error("hb_audio_avfilter_graph_init: failed to create abuffer source (%d)", result);
        goto fail;
    }

    // Parse filter settings and create the graph
    result = avfilter_graph_parse2(graph->avgraph, full_settings, &in, &out);
    if (result < 0)
    {
        hb_error("hb_audio_avfilter_graph_init: avfilter_graph_parse2 failed (%s)",
                 full_settings);
        goto fail;
    }

    // Link input -> filter chain
    result = avfilter_link(graph->input, 0, in->filter_ctx, 0);
    if (result != 0)
    {
        hb_error("hb_audio_avfilter_graph_init: failed to link abuffer source");
        goto fail;
    }

    // Create abuffersink
    result = avfilter_graph_create_filter(&graph->output,
                                           avfilter_get_by_name("abuffersink"),
                                           "out", NULL, NULL, graph->avgraph);
    if (result < 0)
    {
        hb_error("hb_audio_avfilter_graph_init: failed to create abuffersink");
        goto fail;
    }

    // Link filter chain -> output
    result = avfilter_link(out->filter_ctx, 0, graph->output, 0);
    if (result != 0)
    {
        hb_error("hb_audio_avfilter_graph_init: failed to link abuffersink");
        goto fail;
    }

    // Configure the graph
    result = avfilter_graph_config(graph->avgraph, NULL);
    if (result < 0)
    {
        char errbuf[256];
        av_strerror(result, errbuf, sizeof(errbuf));
        hb_error("hb_audio_avfilter_graph_init: failed to configure filter graph (%d: %s)",
                 result, errbuf);
        goto fail;
    }

    graph->frame = av_frame_alloc();
    if (graph->frame == NULL)
    {
        hb_error("hb_audio_avfilter_graph_init: failed to allocate AVFrame");
        goto fail;
    }

    graph->in_samplerate = init->samplerate;
    av_channel_layout_copy(&graph->in_ch_layout, &init->ch_layout);

    graph->out_time_base = graph->output->inputs[0]->time_base;
    graph->out_samplerate = graph->output->inputs[0]->sample_rate;
    av_channel_layout_copy(&graph->out_ch_layout, &graph->output->inputs[0]->ch_layout);

    free(full_settings);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    return graph;

fail:
    free(full_settings);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    hb_avfilter_graph_close(&graph);
    return NULL;
}

const char * hb_avfilter_graph_settings(hb_avfilter_graph_t * graph)
{
    return graph->settings;
}

void hb_avfilter_graph_close(hb_avfilter_graph_t ** _g)
{
    hb_avfilter_graph_t * graph = *_g;

    if (graph == NULL)
    {
        return;
    }
    if (graph->avgraph != NULL)
    {
        avfilter_graph_free(&graph->avgraph);
    }
    free(graph->settings);
    av_channel_layout_uninit(&graph->in_ch_layout);
    av_channel_layout_uninit(&graph->out_ch_layout);
    av_frame_free(&graph->frame);
    av_frame_free(&graph->dedup_last_in);
    av_frame_free(&graph->dedup_last_out);
    av_frame_free(&graph->dedup_pending);
    free(graph);
    *_g = NULL;
}

void hb_avfilter_graph_enable_dedup(hb_avfilter_graph_t * graph)
{
    if (graph == NULL || graph->dedup ||
        av_cmp_q(graph->in_time_base, graph->out_time_base) != 0)
    {
        return;
    }
    graph->dedup_last_in  = av_frame_alloc();
    graph->dedup_last_out = av_frame_alloc();
    graph->dedup_pending  = av_frame_alloc();
    if (graph->dedup_last_in == NULL || graph->dedup_last_out == NULL ||
        graph->dedup_pending == NULL)
    {
        av_frame_free(&graph->dedup_last_in);
        av_frame_free(&graph->dedup_last_out);
        av_frame_free(&graph->dedup_pending);
        return;
    }
    graph->dedup = 1;
}

static void dedup_disable(hb_avfilter_graph_t * graph)
{
    graph->dedup = 0;
    av_frame_unref(graph->dedup_last_in);
    av_frame_unref(graph->dedup_last_out);
}

static int dict_equal(const AVDictionary *a, const AVDictionary *b)
{
    const AVDictionaryEntry *e = NULL;

    if (av_dict_count(a) != av_dict_count(b))
    {
        return 0;
    }
    while ((e = av_dict_iterate(a, e)) != NULL)
    {
        const AVDictionaryEntry *o = av_dict_get(b, e->key, NULL, AV_DICT_MATCH_CASE);
        if (o == NULL || strcmp(o->value, e->value))
        {
            return 0;
        }
    }
    return 1;
}

// True when b references exactly the same picture memory and carries the
// same properties as a (only pts/duration may differ), e.g. a CFR
// duplicate produced by hb_buffer_shallow_dup().
static int frames_share_content(const AVFrame *a, const AVFrame *b)
{
    if (a->buf[0] == NULL || b->buf[0] == NULL ||
        a->hw_frames_ctx != NULL || b->hw_frames_ctx != NULL ||
        a->nb_extended_buf != 0 || b->nb_extended_buf != 0 ||
        a->extended_data != a->data || b->extended_data != b->data ||
        a->format != b->format || a->width != b->width ||
        a->height != b->height || a->flags != b->flags ||
        a->repeat_pict != b->repeat_pict || a->pict_type != b->pict_type ||
        a->color_primaries != b->color_primaries ||
        a->color_trc != b->color_trc || a->colorspace != b->colorspace ||
        a->color_range != b->color_range ||
        a->chroma_location != b->chroma_location ||
        av_cmp_q(a->sample_aspect_ratio, b->sample_aspect_ratio) != 0 ||
        a->crop_top != b->crop_top || a->crop_bottom != b->crop_bottom ||
        a->crop_left != b->crop_left || a->crop_right != b->crop_right ||
        a->nb_side_data != b->nb_side_data)
    {
        return 0;
    }
    for (int ii = 0; ii < AV_NUM_DATA_POINTERS; ii++)
    {
        if (a->data[ii] != b->data[ii] || a->linesize[ii] != b->linesize[ii] ||
            (a->buf[ii] == NULL) != (b->buf[ii] == NULL) ||
            (a->buf[ii] != NULL && a->buf[ii]->buffer != b->buf[ii]->buffer))
        {
            return 0;
        }
    }
    for (int ii = 0; ii < a->nb_side_data; ii++)
    {
        const AVFrameSideData *sa = a->side_data[ii], *sb = b->side_data[ii];
        if (sa->type != sb->type || sa->data != sb->data ||
            sa->size != sb->size || sa->buf == NULL || sb->buf == NULL ||
            sa->buf->buffer != sb->buf->buffer ||
            !dict_equal(sa->metadata, sb->metadata))
        {
            return 0;
        }
    }
    return dict_equal(a->metadata, b->metadata);
}

void hb_avfilter_graph_update_init(hb_avfilter_graph_t * graph,
                                   hb_filter_init_t    * init)
{
    // Retrieve the parameters of the output filter
    AVFilterLink *link     = graph->output->inputs[0];
    init->geometry.width   = link->w;
    init->geometry.height  = link->h;
    init->geometry.par.num = link->sample_aspect_ratio.num;
    init->geometry.par.den = link->sample_aspect_ratio.den;
    init->pix_fmt          = link->format;

    init->samplerate       = link->sample_rate;
    av_channel_layout_copy(&init->ch_layout, &link->ch_layout);
}

int hb_avfilter_add_frame(hb_avfilter_graph_t * graph, AVFrame * frame)
{
    return av_buffersrc_add_frame(graph->input, frame);
}

int hb_avfilter_get_frame(hb_avfilter_graph_t * graph, AVFrame * frame)
{
    return av_buffersink_get_frame(graph->output, frame);
}

int hb_avfilter_add_buf(hb_avfilter_graph_t * graph, hb_buffer_t ** buf_in)
{
    int ret;

    if (buf_in != NULL && *buf_in != NULL)
    {
        hb_video_buffer_to_avframe(graph->frame, buf_in);
        if (graph->dedup)
        {
            // A stateless graph maps identical pictures to identical
            // output, so a duplicate input reuses the previous output.
            if (graph->dedup_last_out->buf[0] != NULL &&
                graph->dedup_pending->buf[0] == NULL &&
                frames_share_content(graph->dedup_last_in, graph->frame) &&
                av_frame_ref(graph->dedup_pending, graph->dedup_last_out) >= 0)
            {
                graph->dedup_pending->pts      = graph->frame->pts;
                graph->dedup_pending->duration = graph->frame->duration;
                av_frame_unref(graph->frame);
                return 0;
            }
            av_frame_unref(graph->dedup_last_in);
            av_frame_unref(graph->dedup_last_out);
            if (av_frame_ref(graph->dedup_last_in, graph->frame) < 0)
            {
                dedup_disable(graph);
            }
            graph->dedup_expect      = 1;
            graph->dedup_in_pts      = graph->frame->pts;
            graph->dedup_in_duration = graph->frame->duration;
        }
        ret = av_buffersrc_add_frame(graph->input, graph->frame);
        av_frame_unref(graph->frame);
    }
    else
    {
        if (graph->dedup)
        {
            dedup_disable(graph);
        }
        ret = av_buffersrc_add_frame(graph->input, NULL);
    }

    return ret;
}

hb_buffer_t * hb_avfilter_get_buf(hb_avfilter_graph_t * graph)
{
    if (graph->dedup_pending != NULL && graph->dedup_pending->buf[0] != NULL)
    {
        hb_buffer_t *buf = hb_avframe_to_video_buffer(graph->dedup_pending, graph->out_time_base);
        av_frame_unref(graph->dedup_pending);
        return buf;
    }

    int result = av_buffersink_get_frame(graph->output, graph->frame);
    if (result >= 0)
    {
        if (graph->dedup)
        {
            // Reuse is only valid while every input yields exactly one
            // output carrying the input's timestamps unchanged.
            if (graph->dedup_expect &&
                graph->frame->pts == graph->dedup_in_pts &&
                graph->frame->duration == graph->dedup_in_duration &&
                av_frame_ref(graph->dedup_last_out, graph->frame) >= 0)
            {
                graph->dedup_expect = 0;
            }
            else
            {
                dedup_disable(graph);
            }
        }
        hb_buffer_t *buf = hb_avframe_to_video_buffer(graph->frame, graph->out_time_base);
        av_frame_unref(graph->frame);
        return buf;
    }

    return NULL;
}

int hb_audio_avfilter_add_buf(hb_avfilter_graph_t *graph, hb_buffer_t **buf_in)
{
    int ret;

    if (buf_in != NULL && *buf_in != NULL)
    {
        hb_buffer_t *buf = *buf_in;
        AVFrame *frame = graph->frame;

        frame->nb_samples     = buf->size / (sizeof(float) * graph->in_ch_layout.nb_channels);
        frame->format         = AV_SAMPLE_FMT_FLT;
        frame->sample_rate    = graph->in_samplerate;
        av_channel_layout_copy(&frame->ch_layout, &graph->in_ch_layout);

        // Point frame data directly at buffer data (no copy needed for
        // interleaved format)
        frame->data[0]        = buf->data;
        frame->linesize[0]    = buf->size;
        frame->extended_data  = frame->data;

        // Convert 90kHz timestamps to filter time_base
        frame->pts = av_rescale_q(buf->s.start,
                                   (AVRational){1, 90000},
                                   (AVRational){1, graph->in_samplerate});

        ret = av_buffersrc_add_frame(graph->input, frame);

        // Don't unref since we didn't alloc the data
        frame->data[0]       = NULL;
        frame->extended_data = NULL;
        av_frame_unref(frame);

        hb_buffer_close(buf_in);
    }
    else
    {
        // Flush / EOF
        ret = av_buffersrc_add_frame(graph->input, NULL);
    }

    return ret;
}

hb_buffer_t * hb_audio_avfilter_get_buf(hb_avfilter_graph_t *graph)
{
    int result = av_buffersink_get_frame(graph->output, graph->frame);
    if (result >= 0)
    {
        AVFrame *frame = graph->frame;
        int nb_samples = frame->nb_samples;
        int size = nb_samples * sizeof(float) * graph->out_ch_layout.nb_channels;

        hb_buffer_t *buf = hb_buffer_init(size);
        if (buf == NULL)
        {
            av_frame_unref(frame);
            return NULL;
        }

        // Copy interleaved float data from frame to buffer
        memcpy(buf->data, frame->data[0], size);

        // Convert timestamps back to 90kHz
        buf->s.start = av_rescale_q(frame->pts,
                                     graph->out_time_base,
                                     (AVRational){1, 90000});
        int64_t duration = av_rescale_q(nb_samples,
                                         (AVRational){1, graph->out_samplerate},
                                         (AVRational){1, 90000});
        buf->s.stop = buf->s.start + duration;
        buf->s.type = AUDIO_BUF;

        av_frame_unref(frame);
        return buf;
    }

    return NULL;
}

void hb_avfilter_combine( hb_list_t * list)
{
    hb_filter_object_t  * avfilter = NULL;
    hb_value_t          * settings = NULL;
    int                   ii;

    for (ii = 0; ii < hb_list_count(list); ii++)
    {
        hb_filter_object_t * filter = hb_list_item(list, ii);
        hb_filter_private_t * pv = filter->private_data;
        switch (filter->id)
        {
            case HB_FILTER_AVFILTER:
            case HB_FILTER_YADIF:
            case HB_FILTER_BWDIF:
            case HB_FILTER_DEBLOCK:
            case HB_FILTER_BM3D:
            case HB_FILTER_DEBAND:
            case HB_FILTER_CROP_SCALE:
            case HB_FILTER_PAD:
            case HB_FILTER_ROTATE:
            case HB_FILTER_COLORSPACE:
            case HB_FILTER_GRAYSCALE:
            case HB_FILTER_FORMAT:
            {
                settings = pv->avfilters;
            } break;
            default:
            {
                settings = NULL;
                avfilter = NULL;
            } break;
        }
        if (settings != NULL)
        {
            if (avfilter == NULL)
            {
                hb_filter_private_t * avpv = NULL;
                avfilter = hb_filter_init(HB_FILTER_AVFILTER);
                avfilter->aliased = 1;

                avpv = calloc(1, sizeof(struct hb_filter_private_s));
                avfilter->private_data = avpv;
                avpv->input = pv->input;

                avfilter->settings = hb_value_array_init();
                avpv->dedup_safe = 1;
                hb_list_insert(list, ii, avfilter);
                ii++;
            }

            switch (filter->id)
            {
                case HB_FILTER_CROP_SCALE:
                case HB_FILTER_PAD:
                case HB_FILTER_ROTATE:
                case HB_FILTER_FORMAT:
                    break;
                default:
                {
                    hb_filter_private_t * avpv = avfilter->private_data;
                    avpv->dedup_safe = 0;
                } break;
            }

#if HB_PROJECT_FEATURE_QSV || HB_PROJECT_FEATURE_MF || HB_PROJECT_FEATURE_VCE
            hb_dict_t *avfilter_settings_dict = hb_value_array_get(avfilter->settings, 0);
            hb_dict_t *cur_settings_dict = hb_value_array_get(settings, 0);
#endif

#if HB_PROJECT_FEATURE_QSV
            // Concat qsv settings as one vpp_qsv filter to optimize pipeline
            if (cur_settings_dict && avfilter_settings_dict && hb_dict_get(avfilter_settings_dict, "vpp_qsv"))
            {
                hb_dict_t *avfilter_settings_dict_qsv = hb_dict_get(avfilter_settings_dict, "vpp_qsv");
                hb_dict_t *cur_settings_dict_qsv = hb_dict_get(cur_settings_dict, "vpp_qsv");
                // transpose filter should be applied first separately, then other merged filters
                if (avfilter_settings_dict_qsv && cur_settings_dict_qsv &&
                    hb_dict_get(avfilter_settings_dict_qsv, "transpose") == NULL)
                {
                    hb_dict_merge(avfilter_settings_dict_qsv, cur_settings_dict_qsv);
                }
                else
                {
                    hb_value_array_concat(avfilter->settings, settings);
                }
            }
            else
#endif
#if HB_PROJECT_FEATURE_MF
            // Concat d3d11 settings as one scale_d3d11 filter to optimize pipeline
            if (cur_settings_dict && avfilter_settings_dict && hb_dict_get(avfilter_settings_dict, "scale_d3d11"))
            {
                hb_dict_t *avfilter_settings_dict_d3d11 = hb_dict_get(avfilter_settings_dict, "scale_d3d11");
                hb_dict_t *cur_settings_dict_d3d11 = hb_dict_get(cur_settings_dict, "scale_d3d11");
                if (avfilter_settings_dict_d3d11 && cur_settings_dict_d3d11)
                {
                    hb_dict_merge(avfilter_settings_dict_d3d11, cur_settings_dict_d3d11);
                    
                }
            }
            else
#endif
#if HB_PROJECT_FEATURE_VCE
            // Concat amf settings as one vpp_amf filter to optimize pipeline
            if (cur_settings_dict && avfilter_settings_dict && hb_dict_get(avfilter_settings_dict, "vpp_amf"))
            {
                hb_dict_t *avfilter_settings_dict_amf = hb_dict_get(avfilter_settings_dict, "vpp_amf");
                hb_dict_t *cur_settings_dict_amf = hb_dict_get(cur_settings_dict, "vpp_amf");
                if (avfilter_settings_dict_amf && cur_settings_dict_amf)
                {
                   hb_dict_merge(avfilter_settings_dict_amf, cur_settings_dict_amf);
                }
                else
                {
                   hb_value_array_concat(avfilter->settings, settings);
                }
            }
            else
#endif
            {
                hb_value_array_concat(avfilter->settings, settings);
            }
        }
    }
}

void hb_avfilter_audio_combine(hb_list_t *list)
{
    hb_filter_object_t  *avfilter = NULL;
    hb_value_t          *settings = NULL;

    for (int ii = 0; ii < hb_list_count(list); ii++)
    {
        hb_filter_object_t *filter = hb_list_item(list, ii);
        hb_filter_private_t *pv = filter->private_data;
        switch (filter->id)
        {
            case HB_AUDIO_FILTER_ADECLICK:
            case HB_AUDIO_FILTER_ADECLIP:
            case HB_AUDIO_FILTER_AFFTDN:
            case HB_AUDIO_FILTER_ANLMDN:
            case HB_AUDIO_FILTER_DIALOGUENHANCE:
            case HB_AUDIO_FILTER_CROSSFEED:
            case HB_AUDIO_FILTER_STEREOWIDEN:
            case HB_AUDIO_FILTER_LOUDNORM:
            case HB_AUDIO_FILTER_AGATE:
            case HB_AUDIO_FILTER_ACOMPRESSOR:
            case HB_AUDIO_FILTER_ALIMITER:
            {
                settings = pv->avfilters;
            } break;
            default:
            {
                settings = NULL;
                avfilter = NULL;
            } break;
        }
        if (settings != NULL)
        {
            if (avfilter == NULL)
            {
                hb_filter_private_t *avpv = NULL;
                avfilter = hb_filter_init(HB_AUDIO_FILTER_AVFILTER);
                avfilter->aliased = 1;

                avpv = calloc(1, sizeof(struct hb_filter_private_s));
                avfilter->private_data = avpv;
                avpv->input = pv->input;

                avfilter->settings = hb_value_array_init();
                hb_list_insert(list, ii, avfilter);
                ii++;
            }

            hb_value_array_concat(avfilter->settings, settings);
        }
    }
}

void hb_avfilter_append_dict(hb_value_array_t * filters,
                           const char * name, hb_value_t * settings)
{
    hb_dict_t * filter_dict = hb_dict_init();

    hb_dict_set(filter_dict, name, settings);
    hb_value_array_append(filters, filter_dict);
}

