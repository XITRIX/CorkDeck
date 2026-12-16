/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <libavcodec/avcodec.h>

struct media_hw;
extern int wine_nx_hw_video;
struct media_hw *media_hw_create(const AVCodecContext *ctx);
void media_hw_close(struct media_hw *hw);
void media_hw_release(struct media_hw *hw);
int media_hw_send(struct media_hw *hw, const AVPacket *pkt);
int media_hw_receive(struct media_hw *hw, AVFrame *frame, int drain);
int media_hw_flush(struct media_hw *hw);
