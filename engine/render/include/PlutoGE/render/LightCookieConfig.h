#pragma once

// Light cookies on the GPU (docs/LIGHT_COOKIES.md, render/src/lighting/LightCookieAtlas.h, BasicLit.slang
// localLightCookie), shared by C++ and Slang. The atlas stacks PLUTO_LIGHT_COOKIE_CAPACITY square layers of
// PLUTO_LIGHT_COOKIE_SIZE texels vertically; a spot light's record names its layer plus one in extra.z.
#define PLUTO_LIGHT_COOKIE_CAPACITY 8
#define PLUTO_LIGHT_COOKIE_SIZE 256
// Lit surfaces' set 0 binding (BasicLit.slang lightCookieAtlas) and the renderer's texture slot for it.
#define PLUTO_LIGHT_COOKIE_BINDING 52
#define PLUTO_LIGHT_COOKIE_SLOT 48
