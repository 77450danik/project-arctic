layout(set = 0, binding = 0) uniform sampler2D u_tex;    /* the backdrop, blurred */
layout(set = 1, binding = 0) uniform sampler2D u_noise;  /* WinUI's NoiseAsset_256X256 */

/* The acrylic of Windows 11, as WinUI's AcrylicBrush builds it: over the
 * blurred backdrop a luminosity blend with the luminosity colour (lightness
 * from it, hue and saturation from the backdrop), then a colour blend with the
 * tint (hue and saturation from the tint), then the noise texture, tiled, at
 * 2 %. The colours and opacities are worked out by vk.c (draw_backdrop) the
 * way AcrylicBrush does from a tint colour and its opacity:
 *   pc.color          the tint, its alpha the effective tint opacity
 *   pc.half_px, key   the luminosity colour (r g, b a)
 *   pc.mode           1: acrylic; 0: a plain blur under a see-through tint
 * Blends as Direct2D's (and the PDF's) Luminosity and Color modes. */

float lum( vec3 c ) { return dot( c, vec3( 0.3, 0.59, 0.11 ) ); }

vec3 clip_color( vec3 c )
{
    float l = lum( c ), n = min( c.r, min( c.g, c.b ) ), x = max( c.r, max( c.g, c.b ) );
    if (n < 0.0) c = l + (c - l) * l / (l - n);
    if (x > 1.0) c = l + (c - l) * (1.0 - l) / (x - l);
    return c;
}

vec3 set_lum( vec3 c, float l ) { return clip_color( c + (l - lum( c )) ); }

void main()
{
    vec3 c = texture( u_tex, v_uv ).rgb;

    if (pc.mode > 0.5)
    {
        vec4 lumcolor = vec4( pc.half_px, pc.key );
        c = mix( c, set_lum( c, lum( lumcolor.rgb ) ), lumcolor.a );
        c = mix( c, set_lum( pc.color.rgb, lum( c ) ), pc.color.a );
        float n = texture( u_noise, v_pos / 256.0 ).r;
        c = mix( c, vec3( n ), 0.02 );
    }
    else
    {
        float l = dot( c, vec3( 0.2126, 0.7152, 0.0722 ) );
        c = clamp( mix( vec3( l ), c, 1.25 ), 0.0, 1.0 );
        c = mix( c, pc.color.rgb, pc.color.a );
    }
    o_color = vec4( clamp( c, 0.0, 1.0 ), 1.0 ) * (pc.opacity * coverage());
}
