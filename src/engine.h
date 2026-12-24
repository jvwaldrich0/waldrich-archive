// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Everything that reads or writes an archive, by libarchive. It runs in a helper process, one for each task (see job.h),
// so a file that breaks the library, never ends or asks for too much memory only takes that process with it. The kernel
// keeps it from the network, from starting programs and from the files of the person: what it extracts goes, under a
// number, to a private folder that it was given, and the window decides where each file goes from there.
namespace Engine
{
int run(); // the helper process
bool confine(int folder, const char *const *readable, int count); // this process, for good; -1 for no folder
}
