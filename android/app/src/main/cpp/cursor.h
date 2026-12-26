// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor, which follows the finger between the frames (cursor.cc).
#pragma once
#include "rt.h"

namespace rt {

struct Layer;
bool cursorLayer(Layer* l);  // what the page draws it on, CSS px; false: none now
std::function<void(int fence)> cursorPicture(
    const CompRef& ref, void* ahb, int side, int transform, int windowW, int windowH);
bool cursorFollows();  // it is on the screen and moves with a finger, at each report
void cursorReset();
void cursorSurfaceGone();
void cursorCannot(const char* why);
void H_cursor(const v8::FunctionCallbackInfo<v8::Value>& a);

}  // namespace rt
