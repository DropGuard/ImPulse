#pragma once

#include "sourcecontainers/loadpolicy.h"

// Request construction only: read Settings and display state on the GUI thread.
// Jobs include the value header instead and keep their own immutable snapshot.
LoadPolicy captureLoadPolicy();
