/* Packet-level PSP ATRAC decoding through the public FFmpeg API.
 * The guest owns stream scheduling. Each call consumes one compressed frame. */
#include "atrac.h"
#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
#include <stdlib.h>
#include <string.h>

struct AtracDecoder {
    AVCodecContext *context;
    AVPacket *packet;
    AVFrame *frame;
    SwrContext *convert;
    int dst_channels;
};

void atrac_decoder_free(AtracDecoder *d) {
    if (!d) return;
    swr_free(&d->convert);
    av_packet_free(&d->packet);
    av_frame_free(&d->frame);
    avcodec_free_context(&d->context);
    free(d);
}

AtracDecoder *atrac_decoder_create(int kind, int channels, int rate, int bytes) {
    if (channels<1 || channels>2 || bytes<=0 || rate<=0) return NULL;
    const AVCodec *codec=avcodec_find_decoder(kind == 0x1001 ? AV_CODEC_ID_ATRAC3 : AV_CODEC_ID_ATRAC3P);
    if (!codec) return NULL;
    AtracDecoder *d=calloc(1,sizeof *d);
    if (!d) return NULL;
    d->packet=av_packet_alloc();
    d->frame=av_frame_alloc();
    AVCodecContext *c=d->context=avcodec_alloc_context3(codec);
    if (!c || !d->packet || !d->frame) goto fail;
    av_channel_layout_default(&c->ch_layout,channels);
    c->sample_rate=rate;
    c->block_align=bytes;
    c->thread_count=1;
    if (kind == 0x1001) {
        /* RIFF WAVEFORMATEX tag 0x0270. A joint stereo pair shares one 96-byte unit. */
        c->extradata_size=14;
        c->extradata=av_mallocz(14+AV_INPUT_BUFFER_PADDING_SIZE);
        if (!c->extradata) goto fail;
        int joint=(channels == 2 && bytes == 96);
        AV_WL16(c->extradata,1);
        AV_WL32(c->extradata+2,1024*channels);
        AV_WL16(c->extradata+6,joint);
        AV_WL16(c->extradata+8,joint);
        AV_WL16(c->extradata+10,1);
    }
    if (avcodec_open2(c,codec,NULL)<0) goto fail;
    return d;
fail:
    atrac_decoder_free(d);
    return NULL;
}

void atrac_decoder_flush(AtracDecoder *d) {
    if (!d) return;
    avcodec_flush_buffers(d->context);
    swr_free(&d->convert);
}

int atrac_decoder_decode(AtracDecoder *d,const uint8_t *packet,int bytes,int16_t *out,int channels,int frames) {
    if (!d || !packet || bytes<=0 || !out || channels<1 || channels>2 || frames<1) return -1;
    av_packet_unref(d->packet);
    av_frame_unref(d->frame);
    if (av_new_packet(d->packet,bytes)<0) return -1;
    memcpy(d->packet->data,packet,bytes);
    int rc=avcodec_send_packet(d->context,d->packet);
    if (rc<0) return -1;
    AVFrame *f=d->frame;
    rc=avcodec_receive_frame(d->context,f);
    if (rc==AVERROR(EAGAIN)) return 0;
    if (rc<0 || f->nb_samples>frames) return -1;
    if (!d->convert || d->dst_channels!=channels) {
        AVChannelLayout layout={0};
        av_channel_layout_default(&layout,channels);
        swr_free(&d->convert);
        rc=swr_alloc_set_opts2(&d->convert,&layout,AV_SAMPLE_FMT_S16,f->sample_rate,
                              &f->ch_layout,f->format,f->sample_rate,0,NULL);
        av_channel_layout_uninit(&layout);
        if (rc<0 || swr_init(d->convert)<0) { swr_free(&d->convert); return -1; }
        d->dst_channels=channels;
    }
    uint8_t *dst=(uint8_t *)out;
    return swr_convert(d->convert,&dst,frames,(const uint8_t **)f->extended_data,f->nb_samples);
}
