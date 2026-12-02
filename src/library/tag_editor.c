#define _GNU_SOURCE
#include "library.h"
#include "i18n.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/dict.h>
#include <libavutil/mem.h>
#include <libavutil/avutil.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char *tagget(AVFormatContext *fc, const char *k) {
    AVDictionaryEntry *e = av_dict_get(fc->metadata, k, NULL, 0);
    if (e && e->value[0]) return e->value;
    for (unsigned i = 0; i < fc->nb_streams; i++) {   /* ogg/opus keep tags per stream */
        e = av_dict_get(fc->streams[i]->metadata, k, NULL, 0);
        if (e && e->value[0]) return e->value;
    }
    return NULL;
}

static const char *first_tag(AVFormatContext *fc, const char *a, const char *b, const char *c) {
    const char *v = tagget(fc, a);
    if (!v && b) v = tagget(fc, b);
    if (!v && c) v = tagget(fc, c);
    return v;
}

static void copy_tag(char *dst, size_t dst_sz, AVFormatContext *fc,
                     const char *a, const char *b, const char *c) {
    const char *v = first_tag(fc, a, b, c);
    snprintf(dst, dst_sz, "%s", v ? v : "");
}

int tags_read(const char *path, Tags *t) {
    memset(t, 0, sizeof *t);
    AVFormatContext *fc = NULL;
    if (avformat_open_input(&fc, path, NULL, NULL) < 0) return -1;
    copy_tag(t->title,       sizeof t->title,       fc, "title", NULL, NULL);
    copy_tag(t->artist,      sizeof t->artist,      fc, "artist", NULL, NULL);
    copy_tag(t->album,       sizeof t->album,       fc, "album", NULL, NULL);
    copy_tag(t->albumartist, sizeof t->albumartist, fc, "album_artist", "albumartist", NULL);
    copy_tag(t->track,       sizeof t->track,       fc, "track", "tracknumber", NULL);
    copy_tag(t->date,        sizeof t->date,        fc, "date", "year", NULL);
    copy_tag(t->genre,       sizeof t->genre,       fc, "genre", NULL, NULL);
    avformat_close_input(&fc);
    return 0;
}

static const char *mux_for(const char *path) {
    const char *d = strrchr(path, '.');
    if (!d) return NULL;
    d++;
    if (!strcasecmp(d, "mp3")) return "mp3";
    if (!strcasecmp(d, "flac")) return "flac";
    if (!strcasecmp(d, "ogg") || !strcasecmp(d, "oga")) return "ogg";
    if (!strcasecmp(d, "opus")) return "opus";
    if (!strcasecmp(d, "m4a")) return "ipod";
    if (!strcasecmp(d, "wav")) return "wav";
    return NULL;
}

static void md_put(AVDictionary **md, const char *key, const char *val) {
    av_dict_set(md, key, val && val[0] ? val : NULL, 0);
}

int tags_write(const char *path, const Tags *t, char *err, size_t en) {
    AVFormatContext *ic = NULL, *oc = NULL, *vc = NULL;
    AVPacket *pkt = NULL; AVDictionary *opts = NULL;
    int *map = NULL, rc = -1, wrote_header = 0, first_audio = -1, n_out = 0;
    double in_dur = 0;
    char tmp[600], bak[600];
    const char *fmt = mux_for(path);
    if (!fmt) { snprintf(err, en, "%s", TR("不支持编辑此格式标签", "This file type can't be tagged")); return -1; }
    const char *ext = strrchr(path, '.'), *sl = strrchr(path, '/');
    int dirlen = sl ? (int)(sl - path + 1) : 0;
    snprintf(tmp, sizeof tmp, "%.*s.vibe_edit%s", dirlen, path, ext);       /* hidden, so the library scan ignores it */
    snprintf(bak, sizeof bak, "%.*s.vibe_bak%s", dirlen, path, ext);

    if (avformat_open_input(&ic, path, NULL, NULL) < 0 || avformat_find_stream_info(ic, NULL) < 0) { snprintf(err, en, "%s", TR("无法读取文件", "Can't read the file")); goto end; }
    in_dur = ic->duration > 0 ? ic->duration / (double)AV_TIME_BASE : 0;
    if (avformat_alloc_output_context2(&oc, NULL, fmt, tmp) < 0 || !oc) { snprintf(err, en, TR("当前版本不支持写入 %s 文件", "This build can't write %s files"), fmt); goto end; }
    map = av_malloc_array(ic->nb_streams ? ic->nb_streams : 1, sizeof(int));
    if (!map) { snprintf(err, en, "%s", TR("内存不足", "Out of memory")); goto end; }

    const AVStream *in_audio = NULL;
    for (unsigned i = 0; i < ic->nb_streams; i++) {
        AVStream *is = ic->streams[i];
        int pic = (is->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
        map[i] = -1;
        if (is->codecpar->codec_type != AVMEDIA_TYPE_AUDIO && !pic) continue;
        if (!pic && first_audio >= 0) continue;                              /* one audio stream is all a music file has */
        AVStream *os = avformat_new_stream(oc, NULL);
        if (!os || avcodec_parameters_copy(os->codecpar, is->codecpar) < 0) { snprintf(err, en, "%s", TR("音频流初始化失败", "Stream setup failed")); goto end; }
        os->codecpar->codec_tag = 0;
        os->time_base = is->time_base;
        if (pic) {
            os->disposition = AV_DISPOSITION_ATTACHED_PIC;
            if (av_packet_ref(&os->attached_pic, &is->attached_pic) < 0) { snprintf(err, en, "%s", TR("封面复制失败", "Cover copy failed")); goto end; }
        } else { first_audio = n_out; in_audio = is; }
        map[i] = (int)n_out++;
    }
    if (first_audio < 0) { snprintf(err, en, "%s", TR("未找到音频流", "No audio stream found")); goto end; }

    /* tags: everything already there, with our fields replaced (an empty field removes the tag) */
    av_dict_copy(&oc->metadata, ic->metadata, 0);
    if (in_audio) av_dict_copy(&oc->metadata, in_audio->metadata, AV_DICT_DONT_OVERWRITE);     /* ogg/opus keep tags per stream */
    int vorbis = !strcmp(fmt, "flac") || !strcmp(fmt, "ogg") || !strcmp(fmt, "opus");
    md_put(&oc->metadata, "title", t->title);
    md_put(&oc->metadata, "artist", t->artist);
    md_put(&oc->metadata, "album", t->album);
    md_put(&oc->metadata, "date", t->date);
    md_put(&oc->metadata, "genre", t->genre);
    if (vorbis) {                                                             /* the names players expect in Vorbis comments */
        md_put(&oc->metadata, "track", NULL); md_put(&oc->metadata, "album_artist", NULL);
        md_put(&oc->metadata, "TRACKNUMBER", t->track); md_put(&oc->metadata, "ALBUMARTIST", t->albumartist);
    } else {
        md_put(&oc->metadata, "track", t->track); md_put(&oc->metadata, "album_artist", t->albumartist);
    }
    if (!strcmp(fmt, "ogg") || !strcmp(fmt, "opus")) {                        /* the Ogg muxer writes comments from the stream */
        AVStream *as = oc->streams[first_audio];
        av_dict_free(&as->metadata);
        av_dict_copy(&as->metadata, oc->metadata, 0);
    }
    if (!strcmp(fmt, "mp3")) av_dict_set(&opts, "id3v2_version", "3", 0);

    if (!(oc->oformat->flags & AVFMT_NOFILE) && avio_open(&oc->pb, tmp, AVIO_FLAG_WRITE) < 0) { snprintf(err, en, "%s", TR("无法写入临时文件（SD 卡已满？）", "Can't write next to the song (SD card full?)")); goto end; }
    if (avformat_write_header(oc, &opts) < 0) { snprintf(err, en, "%s", TR("无法写入文件头", "Couldn't start writing the tags")); goto end; }
    wrote_header = 1;

    pkt = av_packet_alloc();
    if (!pkt) { snprintf(err, en, "%s", TR("内存不足", "Out of memory")); goto end; }
    while (av_read_frame(ic, pkt) >= 0) {
        int oi = pkt->stream_index >= 0 && pkt->stream_index < (int)ic->nb_streams ? map[pkt->stream_index] : -1;
        if (oi < 0) { av_packet_unref(pkt); continue; }
        AVStream *is = ic->streams[pkt->stream_index], *os = oc->streams[oi];
        av_packet_rescale_ts(pkt, is->time_base, os->time_base);
        pkt->stream_index = oi; pkt->pos = -1;
        if (av_interleaved_write_frame(oc, pkt) < 0) { av_packet_unref(pkt); snprintf(err, en, "%s", TR("写入失败（SD 卡已满？）", "Write failed (SD card full?)")); goto end; }
    }
    if (av_write_trailer(oc) < 0) { snprintf(err, en, "%s", TR("写入文件尾失败", "Couldn't finish the file")); goto end; }
    wrote_header = 0;
    if (!(oc->oformat->flags & AVFMT_NOFILE)) avio_closep(&oc->pb);
    avformat_close_input(&ic);                                                 /* release the original before swapping */

    /* check the new file before it replaces anything */
    if (avformat_open_input(&vc, tmp, NULL, NULL) < 0 || avformat_find_stream_info(vc, NULL) < 0) { snprintf(err, en, "%s", TR("新文件校验失败，已保留原文件", "The new file didn't verify; original kept")); goto end; }
    int has_audio = 0;
    for (unsigned i = 0; i < vc->nb_streams; i++) if (vc->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) has_audio = 1;
    double out_dur = vc->duration > 0 ? vc->duration / (double)AV_TIME_BASE : 0;
    avformat_close_input(&vc);
    if (!has_audio || (in_dur > 0 && out_dur > 0 && fabs(in_dur - out_dur) > 1.5)) { snprintf(err, en, "%s", TR("新文件校验失败，已保留原文件", "The new file didn't verify; original kept")); goto end; }

    {
        int sfd = open(tmp, O_RDONLY);
        if (sfd >= 0) { fsync(sfd); close(sfd); }
    }
    if (rename(path, bak) != 0) { snprintf(err, en, "%s", TR("无法替换原文件", "Couldn't replace the original")); goto end; }
    if (rename(tmp, path) != 0) { rename(bak, path); snprintf(err, en, "%s", TR("无法替换原文件", "Couldn't replace the original")); goto end; }
    unlink(bak);
    rc = 0;
end:
    if (wrote_header && oc) av_write_trailer(oc);
    if (oc) { if (oc->pb && !(oc->oformat->flags & AVFMT_NOFILE)) avio_closep(&oc->pb); avformat_free_context(oc); }
    if (ic) avformat_close_input(&ic);
    if (vc) avformat_close_input(&vc);
    if (pkt) av_packet_free(&pkt);
    av_dict_free(&opts);
    av_freep(&map);
    if (rc != 0) unlink(tmp);
    return rc;
}
