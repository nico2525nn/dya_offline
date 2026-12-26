// SPDX-License-Identifier: GPL-3.0-or-later
// The JS thread's cores and what Android is told of its work (threads.cc).
#pragma once
#include <string>

namespace rt {

void thrSet(int tid);  // the JS thread
void thrApply();
void thrAnyCore();  // for a thread made by the pinned one, which inherits its cores
void thrRefresh();  // pins again what the system unpinned (affinity)
std::string thrDescribe();
void adpfFrame(double workMs, double vsyncMs);  // each vsync's work on the JS thread
void adpfClose();
double adpfReports();

}  // namespace rt
