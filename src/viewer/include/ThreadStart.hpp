///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

namespace libvgcode
{

// Sets the host's start hook, which each thread the library starts calls first, before any of its work, so the host
// can register the thread as its own. Set it once, before the first load; it is only read afterwards. There is none by
// default.
void set_thread_start_hook(void (*hook)());

} // namespace libvgcode
