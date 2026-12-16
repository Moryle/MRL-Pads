#pragma once
#include <direct.h>
#include <string.h>
#ifdef __cplusplus
#include <string>
#endif
#define mkdir(p, m) _mkdir(p)
#define MORYLE_ASSET_ROOT "OneFamily/app"
