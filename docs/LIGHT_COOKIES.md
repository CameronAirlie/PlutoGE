# Light cookies

A cookie is an image projected through a spot light, like a slide in a projector. It tints and masks the light: sun
through a window frame, dappled light under leaves, a stage gobo, a stained-glass window. Unreal calls this a "light
function" texture, and Unity calls it a "cookie".

## Using a cookie

Set **Cookie** on a **Spot Light** to a texture asset (pick it in the inspector or drag it from the Content Browser).

- White passes the light, black blocks it, and colours tint it. The image is read as sRGB colour.
- The image fills the spot's outer cone. Its corners fall outside the cone, so keep the important parts within the
  circle the cone draws.
- The image's right edge follows the light's x (right) axis. Rotate the light around its beam to turn the image.
- Cookies tint direct light and its specular highlights. Volumetric fog and global illumination use the uncookied light.

Point and rect lights have no cookie.

## Limits

A frame lights with up to 8 different cookie textures (`PLUTO_LIGHT_COOKIE_CAPACITY`). Lights that share a texture
share one slot. Past 8, further spot lights shine without their cookie, and the viewport shows "N cookies over budget".

Each cookie is resampled to 256 x 256 (`PLUTO_LIGHT_COOKIE_SIZE`) when it first lights a frame. Fine detail beyond that
is lost, so large source images gain nothing. A reference that cannot be loaded is kept, so the scene still saves it,
and the light shines without a cookie.

## Code

`scene::Light::cookieReference` and `cookie` are set with `LightComponent::SetCookie`. The image's right axis is
`Light::right`. For render-only use, set `render::BasicPointLight::cookie` (a texture handle) and `cookieRight` on a
`BasicLighting::SpotLight`.

`LightCookieAtlas` (`render/src/lighting`) gives each cookie texture a layer of one sRGB atlas and draws it there with
`LightCookieCopy.slang` when the texture first takes the layer. The spot's record holds the layer plus one in `extra.z`
and the right axis in `shape.yzw`. `BasicLit.slang` `localLightCookie` projects the cone onto the layer.
