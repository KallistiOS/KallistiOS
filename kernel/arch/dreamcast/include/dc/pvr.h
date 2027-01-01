/* KallistiOS ##version##

   dc/pvr.h
   Copyright (C) 2002 Megan Potter
   Copyright (C) 2014 Lawrence Sebald
   Copyright (C) 2023 Ruslan Rostovtsev

   Low-level PVR 3D interface for the DC
*/

/** \file    dc/pvr.h
    \brief   Low-level PVR (3D hardware) interface.
    \ingroup pvr

    This file provides support for using the PVR 3D hardware in the Dreamcast.
    Note that this does not handle any sort of perspective transformations or
    anything of the like. This is just a very thin wrapper around the actual
    hardware support.

    This file is used for pretty much everything related to the PVR, from memory
    management to actual primitive rendering.

    \note
    This API does \a not handle any sort of transformations
    (including perspective!) so for that, you should look to KGL.

    \author Megan Potter
    \author Roger Cattermole
    \author Paul Boese
    \author Brian Paul
    \author Lawrence Sebald
    \author Benoit Miller
    \author Ruslan Rostovtsev
*/

#ifndef __DC_PVR_H
#define __DC_PVR_H

#include <kos/cdefs.h>
__BEGIN_DECLS

#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>

#include <dc/memory.h>
#include <dc/sq.h>
#include <kos/img.h>
#include <kos/regfield.h>

/*  Note: This file also #includes headers from dc/pvr/. They are mostly
    at the bottom of the file to be able to use types defined throughout. */

#include "pvr/pvr_mem.h"
#include "pvr/pvr_header.h"

/** \defgroup pvr   PowerVR API
    \brief          Low-level PowerVR GPU Driver.
    \ingroup        video
*/

/* Data types ********************************************************/

/** \defgroup pvr_lists Polygon Lists
    \brief              Types pertaining to PVR list types: opaque, pt, tr, etc
    \ingroup            pvr
*/

/** \defgroup pvr_geometry Geometry
    \brief                 PVR API for managing scene geometry
    \ingroup               pvr
*/

/** \defgroup pvr_primitives Primitives
    \brief                   Polygon and sprite management
    \ingroup                 pvr_geometry
*/

/** \defgroup pvr_ctx Contexts
    \brief            User-friendly intermittent primitive representation
    \ingroup          pvr_primitives
*/

/** \defgroup pvr_mip_bias          Mipmap Bias Modes
    \brief                          Mipmap bias modes for PowerVR primitive contexts
    \ingroup                        pvr_ctx_texture

    @{
*/
typedef enum pvr_mip_bias {
    PVR_MIPBIAS_0_25   = 1,
    PVR_MIPBIAS_0_50   = 2,
    PVR_MIPBIAS_0_75   = 3,
    PVR_MIPBIAS_1_00   = 4,
    PVR_MIPBIAS_1_25   = 5,
    PVR_MIPBIAS_1_50   = 6,
    PVR_MIPBIAS_1_75   = 7,
    PVR_MIPBIAS_2_00   = 8,
    PVR_MIPBIAS_2_25   = 9,
    PVR_MIPBIAS_2_50   = 10,
    PVR_MIPBIAS_2_75   = 11,
    PVR_MIPBIAS_3_00   = 12,
    PVR_MIPBIAS_3_25   = 13,
    PVR_MIPBIAS_3_50   = 14,
    PVR_MIPBIAS_3_75   = 15,
    PVR_MIPBIAS_NORMAL = PVR_MIPBIAS_1_00    /* txr_mipmap_bias */
} pvr_mip_bias_t;
/** @} */

/** \defgroup pvr_uv_flip           U/V Flip Mode
    \brief                          Enable or disable U/V flipping on the PVR
    \ingroup                        pvr_ctx_texture

    These flags determine what happens when U/V coordinate values exceed 1.0.
    In any of the flipped cases, the specified coordinate value will flip around
    after 1.0, essentially mirroring the image. So, if you displayed an image
    with a U coordinate of 0.0 on the left hand side and 2.0 on the right hand
    side with U flipping turned on, you'd have an image that was displayed twice
    as if mirrored across the middle. This mirroring behavior happens at every
    unit boundary (so at 2.0 it returns to normal, at 3.0 it flips, etc).

    The default case is to disable mirroring. In addition, clamping of the U/V
    coordinates by PVR_UVCLAMP_U, PVR_UVCLAMP_V, or PVR_UVCLAMP_UV will disable
    the mirroring behavior.
    @{
*/
typedef enum pvr_uv_flip {
    PVR_UVFLIP_NONE, /**< No flipped coordinates */
    PVR_UVFLIP_V,    /**< Flip V only */
    PVR_UVFLIP_U,    /**< Flip U only */
    PVR_UVFLIP_UV    /**< Flip U and V */
} pvr_uv_flip_t;
/** @} */

/** \defgroup pvr_uv_clamp  U/V Clamp Mode
    \brief                  Enable or disable clamping of U/V on the PVR
    \ingroup                pvr_ctx_texture

    These flags determine whether clamping will be applied to U/V coordinate
    values that exceed 1.0. If enabled, these modes will explicitly override the
    flip/mirroring modes (PVR_UVFLIP_U, PVR_UVFLIP_V, and PVR_UVFLIP_UV), and
    will instead ensure that the coordinate(s) in question never exceed 1.0.
    @{
*/
typedef enum pvr_uv_clamp {
    PVR_UVCLAMP_NONE, /**< Disable clamping */
    PVR_UVCLAMP_V,    /**< Clamp V only */
    PVR_UVCLAMP_U,    /**< Clamp U only */
    PVR_UVCLAMP_UV    /**< Clamp U and V */
} pvr_uv_clamp_t;
/** @} */

/** \brief   PVR polygon context.
    \ingroup pvr_ctx

    You should use this more human readable format for specifying your polygon
    contexts, and then compile them into polygon headers when you are ready to
    start using them.

    This has embedded structures in it for two reasons; the first reason is to
    make it easier for me to add new stuff later without breaking existing code.
    The second reason is to make it more readable and usable.

    Unfortunately, it seems that Doxygen chokes up a little bit on this
    structure, and others like it. The documentation should still be mostly
    understandable though...

    \headerfile dc/pvr.h
*/
typedef struct {
    pvr_list_t  list_type;  /**< \brief Primitive list */
    struct {
        bool                alpha;          /**< \brief Enable alpha outside modifier */
        bool                shading;        /**< \brief Enable gourad shading */
        pvr_fog_type_t      fog_type;       /**< \brief Fog type outside modifier */
        pvr_cull_mode_t     culling;        /**< \brief Culling mode */
        bool                color_clamp;    /**< \brief Enable color clamping outside modifer */
        pvr_clip_mode_t     clip_mode;      /**< \brief Clipping mode */
        bool                modifier_mode;  /**< \brief True normal; false: cheap shadow */
        bool                specular;       /**< \brief Enable offset color outside modifier */
        bool                alpha2;         /**< \brief Enable alpha inside modifier */
        pvr_fog_type_t      fog_type2;      /**< \brief Fog type inside modifier */
        bool                color_clamp2;   /**< \brief Enable color clamping inside modifer */
        pvr_strip_len_t     strip_len;      /**< \brief Max triangles per strip piece stored by the TA
                                                 (defaults to PVR_STRIP_LEN_6) */
    } gen;                                  /**< \brief General parameters */
    struct {
        pvr_blend_mode_t    src;            /**< \brief Source blending mode outside modifier */
        pvr_blend_mode_t    dst;            /**< \brief Dest blending mode outside modifier */
        bool                src_enable;     /**< \brief Source blending enable outside modifier */
        bool                dst_enable;     /**< \brief Dest blending enable outside modifier */
        pvr_blend_mode_t    src2;           /**< \brief Source blending mode inside modifier */
        pvr_blend_mode_t    dst2;           /**< \brief Dest blending mode inside modifier */
        bool                src_enable2;    /**< \brief Source blending mode inside modifier */
        bool                dst_enable2;    /**< \brief Dest blending mode inside modifier */
    } blend;                                /**< \brief Blending parameters */
    struct {
        pvr_color_fmts_t    color;      /**< \brief Color format in vertex */
        bool                uv;         /**< \brief True: 16-bit floating-point U/Vs; False: 32-bit */
        bool                modifier;   /**< \brief Enable modifier effects */
    } fmt;                              /**< \brief Format control */
    struct {
        pvr_depthcmp_mode_t comparison; /**< \brief Depth comparison mode */
        bool                write;      /**< \brief Enable depth writes */
    } depth;                            /**< \brief Depth comparison/write modes */
    struct {
        bool                enable;         /**< \brief Enable/disable texturing */
        pvr_filter_mode_t   filter;         /**< \brief Filtering mode */
        bool                mipmap;         /**< \brief Enable/disable mipmaps */
        pvr_mip_bias_t      mipmap_bias;    /**< \brief Mipmap bias */
        pvr_uv_flip_t       uv_flip;        /**< \brief Enable/disable U/V flipping */
        pvr_uv_clamp_t      uv_clamp;       /**< \brief Enable/disable U/V clamping */
        bool                alpha;          /**< \brief True to _disable_ texture alpha */
        pvr_txr_shading_mode_t  env;        /**< \brief Texture color contribution */
        int     width;          /**< \brief Texture width (requires a power of 2) */
        int     height;         /**< \brief Texture height (requires a power of 2) */
        int     format;         /**< \brief Texture format
                                     \see   pvr_txr_fmts */
        pvr_ptr_t base;         /**< \brief Texture pointer */
    } txr,                  /**< \brief Texturing params outside modifier */
      txr2;                 /**< \brief Texturing params inside modifier */
} pvr_poly_cxt_t;

/** \brief   PVR sprite context.
    \ingroup pvr_ctx

    You should use this more human readable format for specifying your sprite
    contexts, and then compile them into sprite headers when you are ready to
    start using them.

    Unfortunately, it seems that Doxygen chokes up a little bit on this
    structure, and others like it. The documentation should still be mostly
    understandable though...

    \headerfile dc/pvr.h
*/
typedef struct {
    pvr_list_t  list_type;  /**< \brief Primitive list */
    struct {
        bool            alpha;          /**< \brief Enable alpha */
        pvr_fog_type_t  fog_type;       /**< \brief Fog type */
        pvr_cull_mode_t culling;        /**< \brief Culling mode */
        bool            color_clamp;    /**< \brief Enable color clamp */
        pvr_clip_mode_t clip_mode;      /**< \brief Clipping mode */
        bool            specular;       /**< \brief Enable offset color */
    } gen;                              /**< \brief General parameters */
    struct {
        pvr_blend_mode_t    src;        /**< \brief Source blending mode */
        pvr_blend_mode_t    dst;        /**< \brief Dest blending mode */
        bool                src_enable; /**< \brief Source blending enable */
        bool                dst_enable; /**< \brief Dest blending enable */
    } blend;
    struct {
        pvr_depthcmp_mode_t comparison; /**< \brief Depth comparison mode */
        bool                write;      /**< \brief Enable depth writes */
    } depth;                            /**< \brief Depth comparison/write modes */
    struct {
        bool                enable;         /**< \brief Enable/disable texturing */
        pvr_filter_mode_t   filter;         /**< \brief Filtering mode */
        bool                mipmap;         /**< \brief Enable/disable mipmaps */
        pvr_mip_bias_t      mipmap_bias;    /**< \brief Mipmap bias */
        pvr_uv_flip_t       uv_flip;        /**< \brief Enable/disable U/V flipping */
        pvr_uv_clamp_t      uv_clamp;       /**< \brief Enable/disable U/V clamping */
        bool                alpha;          /**< \brief True to _disable_ texture alpha */
        pvr_txr_shading_mode_t  env;        /**< \brief Texture color contribution */
        int     width;          /**< \brief Texture width (requires a power of 2) */
        int     height;         /**< \brief Texture height (requires a power of 2) */
        int     format;         /**< \brief Texture format
                                     \see   pvr_txr_fmts */
        pvr_ptr_t base;         /**< \brief Texture pointer */
    } txr;                      /**< \brief Texturing params */
} pvr_sprite_cxt_t;

/* Constants for the above structure; thanks to Benoit Miller for these */

/** \defgroup pvr_ctx_attrib Attributes
    \brief                   PVR primitive context attributes
    \ingroup                 pvr_ctx
*/

/** \defgroup pvr_ctx_depth     Depth
    \brief                      Depth attributes for PVR polygon contexts
    \ingroup                    pvr_ctx_attrib
*/

/** \defgroup pvr_ctx_texture Texture
    \brief                    Texture attributes for PVR polygon contexts
    \ingroup                  pvr_ctx_attrib
*/

/** \defgroup pvr_ctx_color     Color
    \brief                      Color attributes for PowerVR primitive contexts
    \ingroup                    pvr_ctx_attrib
*/

/** \defgroup pvr_txr_fmts          Formats
    \brief                          PowerVR texture formats
    \ingroup                        pvr_txr_mgmt

    These are the texture formats that the PVR supports. Note that some of
    these, you can OR together with other values.

    @{
*/
#define PVR_TXRFMT_NONE         0           /**< \brief No texture */
#define PVR_TXRFMT_VQ_DISABLE   (0 << 30)   /**< \brief Not VQ encoded */
#define PVR_TXRFMT_VQ_ENABLE    (1 << 30)   /**< \brief VQ encoded */
#define PVR_TXRFMT_ARGB1555     (0 << 27)   /**< \brief 16-bit ARGB1555 */
#define PVR_TXRFMT_RGB565       (1 << 27)   /**< \brief 16-bit RGB565 */
#define PVR_TXRFMT_ARGB4444     (2 << 27)   /**< \brief 16-bit ARGB4444 */
#define PVR_TXRFMT_YUV422       (3 << 27)   /**< \brief YUV422 format */
#define PVR_TXRFMT_BUMP         (4 << 27)   /**< \brief Bumpmap format */
#define PVR_TXRFMT_PAL4BPP      (5 << 27)   /**< \brief 4BPP paletted format */
#define PVR_TXRFMT_PAL8BPP      (6 << 27)   /**< \brief 8BPP paletted format */
#define PVR_TXRFMT_TWIDDLED     (0 << 26)   /**< \brief Texture is twiddled */
#define PVR_TXRFMT_NONTWIDDLED  (1 << 26)   /**< \brief Texture is not twiddled */
#define PVR_TXRFMT_POW2_STRIDE  (0 << 25)   /**< \brief Stride is a power-of-two */
#define PVR_TXRFMT_X32_STRIDE   (1 << 25)   /**< \brief Stride is multiple of 32 */

/* Compat. */
static const uint32_t PVR_TXRFMT_NOSTRIDE   __depr("Please use PVR_TXRFMT_POW2_STRIDE.") = PVR_TXRFMT_POW2_STRIDE;
static const uint32_t PVR_TXRFMT_STRIDE     __depr("Please use PVR_TXRFMT_X32_STRIDE. Note this may cause breakage as PVR_TXRFMT_STRIDE was never working correctly." ) = PVR_TXRFMT_X32_STRIDE;

/* OR one of these into your texture format if you need it. Note that
   these coincide with the twiddled/stride bits, so you can't have a
   non-twiddled/strided texture that's paletted! */

/** \brief   8BPP palette selector

    \param  x               The palette index */
#define PVR_TXRFMT_8BPP_PAL(x)  ((x) << 25)

/** \brief   4BPP palette selector

    \param  x               The palette index */
#define PVR_TXRFMT_4BPP_PAL(x)  ((x) << 21)
/** @} */

/** \defgroup pvr_ctx_modvol        Modifier Volumes
    \brief                          PowerVR modifier volume polygon context attributes
    \ingroup                        pvr_ctx_attrib
*/

/** \defgroup pvr_mod_modes         Modes
    \brief                          Modifier volume modes for PowerVR primitive contexts
    \ingroup                        pvr_ctx_modvol

    All triangles in a single modifier volume should be of the other poly type,
    except for the last one. That should be either of the other two types,
    depending on whether you want an inclusion or exclusion volume.

    @{
*/
#define PVR_MODIFIER_OTHER_POLY         0   /**< \brief Not the last polygon in the volume */
#define PVR_MODIFIER_INCLUDE_LAST_POLY  1   /**< \brief Last polygon, inclusion volume */
#define PVR_MODIFIER_EXCLUDE_LAST_POLY  2   /**< \brief Last polygon, exclusion volume */
/** @} */

/** \defgroup pvr_primitives_headers Headers
    \brief                           Compiled headers for polygons and sprites
    \ingroup pvr_primitives

    @{
*/

/** \brief   PVR polygon header with intensity color.

    This is the equivalent of pvr_poly_hdr_t, but for use with intensity color.

    \headerfile dc/pvr.h
*/
#define pvr_poly_ic_hdr pvr_poly_hdr
typedef pvr_poly_hdr_t pvr_poly_ic_hdr_t;

/** \brief   PVR polygon header to be used with modifier volumes.

    This is the equivalent of a pvr_poly_hdr_t for use when a polygon is to be
    used with modifier volumes.

    \headerfile dc/pvr.h
*/
#define pvr_poly_mod_hdr pvr_poly_hdr
typedef pvr_poly_hdr_t pvr_poly_mod_hdr_t;

/** \brief   PVR polygon header specifically for sprites.

    This is the equivalent of a pvr_poly_hdr_t for use when a quad/sprite is to
    be rendered. Note that the color data is here, not in the vertices.

    \headerfile dc/pvr.h
*/
#define pvr_sprite_hdr pvr_poly_hdr
typedef pvr_poly_hdr_t pvr_sprite_hdr_t;

/** \brief   Modifier volume header.

    This is the header that should be submitted when dealing with setting a
    modifier volume.

    \headerfile dc/pvr.h
*/
#define pvr_mod_hdr pvr_poly_hdr
typedef pvr_poly_hdr_t pvr_mod_hdr_t;
/** @} */

/** \defgroup pvr_vertex_types  Vertices
    \brief                      PowerVR vertex types
    \ingroup                    pvr_geometry

    @{
*/

/** \brief   Generic PVR vertex type.

    The PVR chip itself supports many more vertex types, but this is the main
    one that can be used with both textured and non-textured polygons, and is
    fairly fast.

    \headerfile dc/pvr.h
*/
typedef struct pvr_vertex {
    alignas(32)
    uint32_t flags;              /**< \brief TA command (vertex flags) */
    float   x;                   /**< \brief X coordinate */
    float   y;                   /**< \brief Y coordinate */
    float   z;                   /**< \brief Z coordinate */
    union {
        struct {
            float u;             /**< \brief Texture U coordinate */
            float v;             /**< \brief Texture V coordinate */
        };
        struct {
            uint32_t argb0;      /**< \brief Vertex color when modified, outside area */
            uint32_t argb1;      /**< \brief Vertex color when modified, inside area */
        };
    };
    uint32_t argb;               /**< \brief Vertex color */
    uint32_t oargb;              /**< \brief Vertex offset color */
} pvr_vertex_t;

/** \brief   PVR vertex type: Non-textured, packed color, affected by modifier
             volume.

    This vertex type has two copies of colors. The second color is used when
    enclosed within a modifier volume.

    \headerfile dc/pvr.h
*/
typedef struct pvr_vertex_pcm {
    alignas(32)
    uint32_t flags;              /**< \brief TA command (vertex flags) */
    float   x;                   /**< \brief X coordinate */
    float   y;                   /**< \brief Y coordinate */
    float   z;                   /**< \brief Z coordinate */
    uint32_t argb0;              /**< \brief Vertex color (outside volume) */
    uint32_t argb1;              /**< \brief Vertex color (inside volume) */
    uint32_t d1;                 /**< \brief Dummy value */
    uint32_t d2;                 /**< \brief Dummy value */
} pvr_vertex_pcm_t;

/** \brief   PVR vertex type: Textured, packed color, affected by modifier volume.

    Note that this vertex type has two copies of colors, offset colors, and
    texture coords. The second set of texture coords, colors, and offset colors
    are used when enclosed within a modifier volume.

    \headerfile dc/pvr.h
*/
typedef struct pvr_vertex_tpcm {
    alignas(32)
    uint32_t flags;              /**< \brief TA command (vertex flags) */
    float   x;                   /**< \brief X coordinate */
    float   y;                   /**< \brief Y coordinate */
    float   z;                   /**< \brief Z coordinate */
    float   u0;                  /**< \brief Texture U coordinate (outside) */
    float   v0;                  /**< \brief Texture V coordinate (outside) */
    uint32_t argb0;              /**< \brief Vertex color (outside) */
    uint32_t oargb0;             /**< \brief Vertex offset color (outside) */
    float   u1;                  /**< \brief Texture U coordinate (inside) */
    float   v1;                  /**< \brief Texture V coordinate (inside) */
    uint32_t argb1;              /**< \brief Vertex color (inside) */
    uint32_t oargb1;             /**< \brief Vertex offset color (inside) */
    uint32_t d1;                 /**< \brief Dummy value */
    uint32_t d2;                 /**< \brief Dummy value */
    uint32_t d3;                 /**< \brief Dummy value */
    uint32_t d4;                 /**< \brief Dummy value */
} pvr_vertex_tpcm_t;

/** \brief   PVR vertex type: Textured sprite.

    This vertex type is to be used with the sprite polygon header and the sprite
    related commands to draw textured sprites. Note that there is no fourth Z
    coordinate. I suppose it just gets interpolated?

    The U/V coordinates in here are in the 16-bit per coordinate form. Also,
    like the fourth Z value, there is no fourth U or V, so it must get
    interpolated from the others.

    \headerfile dc/pvr.h
*/
typedef struct pvr_sprite_txr {
    alignas(32)
    uint32_t flags;               /**< \brief TA command (vertex flags) */
    float   ax;                   /**< \brief First X coordinate */
    float   ay;                   /**< \brief First Y coordinate */
    float   az;                   /**< \brief First Z coordinate */
    float   bx;                   /**< \brief Second X coordinate */
    float   by;                   /**< \brief Second Y coordinate */
    float   bz;                   /**< \brief Second Z coordinate */
    float   cx;                   /**< \brief Third X coordinate */
    float   cy;                   /**< \brief Third Y coordinate */
    float   cz;                   /**< \brief Third Z coordinate */
    float   dx;                   /**< \brief Fourth X coordinate */
    float   dy;                   /**< \brief Fourth Y coordinate */
    uint32_t dummy;               /**< \brief Dummy value */
    uint32_t auv;                 /**< \brief First U/V texture coordinates */
    uint32_t buv;                 /**< \brief Second U/V texture coordinates */
    uint32_t cuv;                 /**< \brief Third U/V texture coordinates */
} pvr_sprite_txr_t;

/** \brief   PVR vertex type: Untextured sprite.

    This vertex type is to be used with the sprite polygon header and the sprite
    related commands to draw untextured sprites (aka, quads).
*/
typedef struct pvr_sprite_col {
    alignas(32)
    uint32_t flags;              /**< \brief TA command (vertex flags) */
    float   ax;                  /**< \brief First X coordinate */
    float   ay;                  /**< \brief First Y coordinate */
    float   az;                  /**< \brief First Z coordinate */
    float   bx;                  /**< \brief Second X coordinate */
    float   by;                  /**< \brief Second Y coordinate */
    float   bz;                  /**< \brief Second Z coordinate */
    float   cx;                  /**< \brief Third X coordinate */
    float   cy;                  /**< \brief Third Y coordinate */
    float   cz;                  /**< \brief Third Z coordinate */
    float   dx;                  /**< \brief Fourth X coordinate */
    float   dy;                  /**< \brief Fourth Y coordinate */
    uint32_t d1;                 /**< \brief Dummy value */
    uint32_t d2;                 /**< \brief Dummy value */
    uint32_t d3;                 /**< \brief Dummy value */
    uint32_t d4;                 /**< \brief Dummy value */
} pvr_sprite_col_t;

/** \brief   PVR vertex type: Modifier volume.

    This vertex type is to be used with the modifier volume header to specify
    triangular modifier areas.
*/
typedef struct pvr_modifier_vol {
    alignas(32)
    uint32_t flags;              /**< \brief TA command (vertex flags) */
    float   ax;                  /**< \brief First X coordinate */
    float   ay;                  /**< \brief First Y coordinate */
    float   az;                  /**< \brief First Z coordinate */
    float   bx;                  /**< \brief Second X coordinate */
    float   by;                  /**< \brief Second Y coordinate */
    float   bz;                  /**< \brief Second Z coordinate */
    float   cx;                  /**< \brief Third X coordinate */
    float   cy;                  /**< \brief Third Y coordinate */
    float   cz;                  /**< \brief Third Z coordinate */
    uint32_t d1;                 /**< \brief Dummy value */
    uint32_t d2;                 /**< \brief Dummy value */
    uint32_t d3;                 /**< \brief Dummy value */
    uint32_t d4;                 /**< \brief Dummy value */
    uint32_t d5;                 /**< \brief Dummy value */
    uint32_t d6;                 /**< \brief Dummy value */
} pvr_modifier_vol_t;

/** @} */

/** \defgroup pvr_commands          TA Command Values
    \brief                          Command values for submitting data to the TA
    \ingroup                        pvr_primitives_headers

    These are are appropriate values for TA commands. Use whatever goes with the
    primitive type you're using.

    @{
*/
#define PVR_CMD_POLYHDR     0x80840000  /**< \brief PVR polygon header.
Striplength set to 2 */
#define PVR_CMD_VERTEX      0xe0000000  /**< \brief PVR vertex data */
#define PVR_CMD_VERTEX_EOL  0xf0000000  /**< \brief PVR vertex, end of strip */
#define PVR_CMD_USERCLIP    0x20000000  /**< \brief PVR user clipping area */
#define PVR_CMD_MODIFIER    0x80000000  /**< \brief PVR modifier volume */
#define PVR_CMD_SPRITE      0xA0000000  /**< \brief PVR sprite header */
/** @} */

/** \defgroup pvr_bitmasks          Constants and Masks
    \brief                          Polygon header constants and masks
    \ingroup                        pvr_primitives_headers

    Note that thanks to the arrangement of constants, this is mainly a matter of
    bit shifting to compile headers...

    @{
*/
#define PVR_TA_CMD_TYPE            GENMASK(26, 24)
#define PVR_TA_CMD_STRIPLEN        GENMASK(19, 18)
#define PVR_TA_CMD_USERCLIP        GENMASK(17, 16)
#define PVR_TA_CMD_MODIFIER        BIT(7)
#define PVR_TA_CMD_MODIFIERMODE    BIT(6)
#define PVR_TA_CMD_CLRFMT          GENMASK(5, 4)
#define PVR_TA_CMD_TXRENABLE       BIT(3)
#define PVR_TA_CMD_SPECULAR        BIT(2)
#define PVR_TA_CMD_SHADE           BIT(1)
#define PVR_TA_CMD_UVFMT           BIT(0)
#define PVR_TA_PM1_DEPTHCMP        GENMASK(31, 29)
#define PVR_TA_PM1_CULLING         GENMASK(28, 27)
#define PVR_TA_PM1_DEPTHWRITE      BIT(26)
#define PVR_TA_PM1_TXRENABLE       BIT(25)
#define PVR_TA_PM1_MODIFIERINST    GENMASK(30, 29)
#define PVR_TA_PM2_SRCBLEND        GENMASK(31, 29)
#define PVR_TA_PM2_DSTBLEND        GENMASK(28, 26)
#define PVR_TA_PM2_SRCENABLE       BIT(25)
#define PVR_TA_PM2_DSTENABLE       BIT(24)
#define PVR_TA_PM2_FOG             GENMASK(23, 22)
#define PVR_TA_PM2_CLAMP           BIT(21)
#define PVR_TA_PM2_ALPHA           BIT(20)
#define PVR_TA_PM2_TXRALPHA        BIT(19)
#define PVR_TA_PM2_UVFLIP          GENMASK(18, 17)
#define PVR_TA_PM2_UVCLAMP         GENMASK(16, 15)
#define PVR_TA_PM2_FILTER          GENMASK(14, 13)
#define PVR_TA_PM2_MIPBIAS         GENMASK(11, 8)
#define PVR_TA_PM2_TXRENV          GENMASK(7, 6)
#define PVR_TA_PM2_USIZE           GENMASK(5, 3)
#define PVR_TA_PM2_VSIZE           GENMASK(2, 0)
#define PVR_TA_PM3_MIPMAP          BIT(31)
#define PVR_TA_PM3_TXRFMT          GENMASK(30, 21)
/** @} */

/* Initialization ****************************************************/
/** \defgroup pvr_init  Initialization
    \brief              Driver initialization and shutdown
    \ingroup            pvr

    Initialization and shutdown: stuff you should only ever have to do
    once in your program.
*/

/** \defgroup pvr_binsizes          Primitive Bin Sizes
    \brief                          Available sizes for primitive bins
    \ingroup                        pvr_init
    @{
*/
#define PVR_BINSIZE_0   0   /**< \brief 0-length (disables the list) */
#define PVR_BINSIZE_8   8   /**< \brief 8-word (32-byte) length */
#define PVR_BINSIZE_16  16  /**< \brief 16-word (64-byte) length */
#define PVR_BINSIZE_32  32  /**< \brief 32-word (128-byte) length */
/** @} */

/** \brief   Settings of one list group (TA list continuation).
    \ingroup pvr_init

    \sa pvr_init_params_t::list_groups, \ref pvr_list_cont
*/
typedef struct pvr_list_group_params {
    /** \brief  Bin sizes of the group's lists, in the order of
                pvr_init_params_t::opb_sizes. PVR_BINSIZE_0 disables a list
                in this group. */
    int     opb_sizes[5];
} pvr_list_group_params_t;

/** \brief   PVR initialization structure
    \ingroup pvr_init

    This structure defines how the PVR initializes various parts of the system,
    including the primitive bin sizes, the vertex buffer size, and whether
    vertex DMA will be enabled.

    You essentially fill one of these in, and pass it to pvr_init().

    \headerfile dc/pvr.h
    \sa pvr_default_params
*/
typedef struct {
    /** \brief  Bin sizes.

        The bins go in the following order: opaque polygons, opaque modifiers,
        translucent polygons, translucent modifiers, punch-thrus
    */
    int     opb_sizes[5];

    /** \brief  Vertex buffer size (should be a nice round number) */
    int     vertex_buf_size;

    /** \brief  Enable vertex DMA?

        Set to non-zero if we want to enable vertex DMA mode. Note that if this
        is set, then _all_ enabled lists need to have a vertex buffer assigned,
        even if you never use that list for anything.
    */
    int     dma_enabled;

    /** \brief  Enable horizontal scaling?

        Set to non-zero if horizontal scaling is to be enabled. By enabling this
        setting and stretching your image to double the native screen width, you
        can get horizontal full-screen anti-aliasing. */
    int     fsaa_enabled;

    /** \brief  Disable translucent polygon autosort?

        Set to non-zero to disable translucent polygon autosorting. By enabling
        this setting, the PVR acts more like a traditional Z-buffered system
        when rendering translucent polygons, meaning you must pre-sort them
        yourself if you want them to appear in the right order. */
    int     autosort_disabled;


    /** \brief  OPB Overflow Count.

        Preallocates this many extra OPBs (sets of tile bins), allowing the PVR
        to use the extra space when there's too much geometry in the first OPB.

        Increasing this value can eliminate artifacts where pieces of geometry
        flicker in and out of existence along the tile boundaries. */

    int     opb_overflow_count;

    /** \brief  Disable vertex buffer double-buffering.

        Use only one vertex buffer, OPB set and tile matrix instead of two.
        There are still two frame buffers, so display stays double-buffered.

        This frees a lot of VRAM: for the same vertex_buf_size, more texture
        RAM is available; or vertex_buf_size can be raised (up to nearly 4MB)
        to fit more geometry per frame. Each byte of vertex buffer still costs
        two bytes of texture RAM.

        The cost is that the Tile Accelerator cannot prepare the next frame
        while the PVR is rendering the current one: the first submission of
        each scene waits for the previous render to finish, so TA and render
        time add up instead of overlapping. Use this when VRAM-limited, not
        when GPU-bound. */
    int     vbuf_doublebuf_disabled;

    /** \brief  Number of list groups per scene (TA list continuation).

        Set to 0 or 1 for the usual single group of lists per scene. Set to 2
        up to \ref PVR_MAX_LIST_GROUPS to send each scene in that many
        groups; pvr_list_continue() closes a group and starts the next. Each
        group has its own set of lists, every enabled list type can be opened
        again in each group, and a later group draws over the colour and depth
        left by the earlier ones. See \ref pvr_list_cont for details.

        Every extra group costs one more set of object pointer bins (the
        opb_sizes above times the tile count, or the group's own sizes, see
        list_groups) per TA buffer, plus 24 bytes of region array per tile.

        List groups work with vertex DMA (dma_enabled) as well: see
        pvr_list_continue().
    */
    int     list_group_count;

    /** \brief  Bin sizes of each list group.

        NULL to give every group the bin sizes in opb_sizes. Otherwise an
        array of list_group_count entries: group g uses the bin sizes in
        list_groups[g].opb_sizes, and opb_sizes is not used. A list with
        bin size PVR_BINSIZE_0 in a group is disabled in that group: it
        can't be opened in it, and costs no bins there. Every group needs at
        least one list.

        So a group that only draws translucent polygons, say, reserves no
        opaque bins. The overflow bins (opb_overflow_count) are shared by all
        groups and sized after the largest group.
    */
    const struct pvr_list_group_params *list_groups;

} pvr_init_params_t;

/** \brief   Maximum value of pvr_init_params_t::list_group_count.
    \ingroup pvr_init

    This is an upper bound, not a value to ask for: every list group takes
    video memory for its bins and its region array entries, and a group that
    a scene doesn't use is still submitted empty, which takes time each frame.
    pvr_init() fails if the buffers don't fit in video memory.
*/
#define PVR_MAX_LIST_GROUPS 32

/** \brief   PVR initialization structure defaults
    \ingroup pvr_init

    These are the default values for pvr_init_params_t used by pvr_init_defaults().

    \sa pvr_init_defaults()
*/
static const pvr_init_params_t pvr_default_params = {
    .opb_sizes = { PVR_BINSIZE_16, PVR_BINSIZE_0, PVR_BINSIZE_16, PVR_BINSIZE_0, PVR_BINSIZE_0 },
    .vertex_buf_size = 512 * 1024,
    .opb_overflow_count = 3
};

/** \brief   Initialize the PVR chip to ready status.
    \ingroup pvr_init

    This function enables the specified lists and uses the specified parameters.
    Note that bins and vertex buffers come from the texture memory pool, so only
    allocate what you actually need. Expects that a 2D mode was initialized
    already using the vid_* API.

    \param  params          The set of parameters to initialize with
    \retval 0               On success
    \retval -1              If the PVR has already been initialized, the video
                            mode active is not suitable for 3D, or the buffers
                            asked for don't fit in video memory
*/
int pvr_init(const pvr_init_params_t *params);

/** \brief   Simple PVR initialization.
    \ingroup pvr_init

    This simpler function initializes the PVR using the default parameters defined in
    pvr_default_params.

    \retval 0               On success
    \retval -1              If the PVR has already been initialized or the video
                            mode active is not suitable for 3D

    \sa pvr_default_params
*/
int pvr_init_defaults(void);

/** \brief   Shut down the PVR chip from ready status.
    \ingroup pvr_init

    This essentially leaves the video system in 2D mode as it was before the
    init.

    \retval 0               On success
    \retval -1              If the PVR has not been initialized
*/
int pvr_shutdown(void);


/* Scene rendering ***************************************************/
/** \defgroup   pvr_scene_mgmt  Scene Submission
    \brief                      PowerVR API for submitting scene geometry
    \ingroup                    pvr

    This API is used to submit triangle strips to the PVR via the TA
    interface in the chip.

    An important side note about the PVR is that all primitive types
    must be submitted grouped together. If you have 10 polygons for each
    list type, then the PVR must receive them via the TA by list type,
    with a list delimiter in between.

    So there are two modes you can use here. The first mode allows you to
    submit data directly to the TA. Your data will be forwarded to the
    chip for processing as it is fed to the PVR module. If your data
    is easily sorted into the primitive types, then this is the fastest
    mode for submitting data.

    The second mode allows you to submit data via main-RAM vertex buffers,
    which will be queued until the proper primitive type is active. In this
    case, each piece of data is copied into the vertex buffer while the
    wrong list is activated, and when the proper list becomes activated,
    the data is all sent at once. Ideally this would be via DMA, right
    now it is by store queues. This has the advantage of allowing you to
    send data in any order and have the PVR functions resolve how it should
    get sent to the hardware, but it is slower.

    The nice thing is that any combination of these modes can be used. You
    can assign a vertex buffer for any list, and it will be used to hold the
    incoming vertex data until the proper list has come up. Or if the proper
    list is already up, the data will be submitted directly. So if most of
    your polygons are opaque, and you only have a couple of translucents,
    you can set a small buffer to gather translucent data and then it will
    get sent when you do a pvr_end_scene().

    Thanks to Mikael Kalms for the idea for this API.

    \note
    Another somewhat subtle point that bears mentioning is that in the normal
    case (interrupts enabled) an interrupt handler will automatically take
    care of starting a frame rendering (after scene_finish()) and also
    flipping pages when appropriate.
*/

/** \defgroup  pvr_vertex_dma   Vertex DMA
    \brief                      Use the DMA to transfer inactive lists to the PVR
    \ingroup                    pvr_scene_mgmt
*/

/** \brief   Is vertex DMA enabled?
    \ingroup pvr_vertex_dma

    \return                 Non-zero if vertex DMA was enabled at init time
*/
int pvr_vertex_dma_enabled(void);

/** \brief   Setup a vertex buffer for one of the list types.
    \ingroup pvr_list_mgmt

    If the specified list type already has a vertex buffer, it will be replaced
    by the new one.

    \note
    Each buffer should actually be twice as long as what you will need to hold
    two frames worth of data).

    \warning
    You should generally not try to do this at any time besides before a frame
    is begun, or Bad Things May Happen.

    \param  list            The primitive list to set the buffer for.
    \param  buffer          The location of the buffer in main RAM. This must be
                            aligned to a 32-byte boundary.
    \param  len             The length of the buffer. This must be a multiple of
                            64, and must be at least 128 (even if you're not
                            using the list).

    \return                 The old buffer location (if any)
*/
void *pvr_set_vertbuf(pvr_list_t list, void *buffer, size_t len);

/** \brief   Retrieve a pointer to the current output location in the DMA buffer
             for the requested list.
    \ingroup pvr_vertex_dma

    Vertex DMA must globally be enabled for this to work. Data may be added to
    this buffer by the user program directly; however, make sure to call
    pvr_vertbuf_written() to notify the system of any such changes.

    \param  list            The primitive list to get the buffer for.

    \return                 The tail of that list's buffer.
*/
void *pvr_vertbuf_tail(pvr_list_t list);

/** \brief   Notify the PVR system that data have been written into the output
             buffer for the given list.
    \ingroup pvr_vertex_dma

    This should always be done after writing data directly to these buffers or
    it will get overwritten by other data.

    \param  list            The primitive list that was modified.
    \param  amt             Number of bytes written. Must be a multiple of 32.
*/
void pvr_vertbuf_written(pvr_list_t list, size_t amt);

/** \brief   Begin collecting data for a frame of 3D output to the off-screen
             frame buffer.
    \ingroup pvr_scene_mgmt

    You must call this function (or pvr_scene_begin_rtt()) for ever frame of
    output.
*/
void pvr_scene_begin(void);

/** \brief   Begin collecting data for a frame of 3D output to the specified
             texture.
    \ingroup pvr_scene_mgmt
    \deprecated Use pvr_scene_begin_rtt() instead.

    This function currently only supports outputting at the same size as the
    actual screen. Thus, make sure rx and ry are at least large enough for that.
    For a 640x480 output, rx will generally be 1024 on input and ry 512, as
    these are the smallest values that are powers of two and will hold the full
    screen sized output.

    \param  txr             The texture to render to.
    \param  rx              Width of the texture buffer (in pixels).
    \param  ry              Height of the texture buffer (in pixels).
*/
void pvr_scene_begin_txr(pvr_ptr_t txr, uint32_t *rx, uint32_t *ry)
    __depr("pvr_scene_begin_txr() is deprecated. Use pvr_scene_begin_rtt().");

/** \brief   Begin collecting scene data for rendering into a texture target
             with an explicit render size.
    \ingroup pvr_scene_mgmt

    This is the preferred render-to-texture API and does not require a
    screen-sized backing texture. The PVR will render into a region of render_w
    by render_h pixels, using stride_px pixels as the backing memory pitch.

    render_w and render_h describe the area to draw. stride_px describes the
    number of pixels between rows in memory and must be greater than or equal
    to render_w. For the initial 16-bit render target implementation,
    stride_px must also be a multiple of 4 pixels.

    \note Initial support is intended for 16-bit render targets, matching the
    deprecated pvr_scene_begin_txr() compatibility wrapper behavior.

    \param  txr             The texture to render to.
    \param  render_w        Width of the render area (in pixels).
    \param  render_h        Height of the render area (in pixels).
    \param  stride_px       Backing texture pitch (in pixels).

    \retval 0               On success.
    \retval -1              If the specified arguments are invalid.
*/
int pvr_scene_begin_rtt(pvr_ptr_t txr, uint32_t render_w,
                        uint32_t render_h, uint32_t stride_px);


/** \defgroup pvr_list_mgmt Polygon Lists
    \brief                  PVR API for managing list submission
    \ingroup                pvr_scene_mgmt
*/

/** \brief   Begin collecting data for the given list type.
    \ingroup pvr_list_mgmt

    Lists do not have to be submitted in any particular order, but all types of
    a list must be submitted at once (unless vertex DMA mode is enabled).

    Note that there is no need to call this function in DMA mode unless you want
    to make use of pvr_prim() for compatibility. This function will
    automatically call pvr_list_finish() if a list is already opened before
    opening the new list.

    \param  list            The list to open.
    \retval 0               On success.
    \retval -1              If the specified list has already been closed.
*/
int pvr_list_begin(pvr_list_t list);

/** \brief   End collecting data for the current list type.
    \ingroup pvr_list_mgmt

    Lists can never be opened again within a single frame once they have been
    closed. Thus submitting a primitive that belongs in a closed list is
    considered an error. Closing a list that is already closed is also an error.

    Note that if you open a list but do not submit any primitives, a blank one
    will be submitted to satisfy the hardware. If vertex DMA mode is enabled,
    then this simply sets the current list pointer to no list, and none of the
    above restrictions apply.

    \retval 0               On success.
    \retval -1              On error.
*/
int pvr_list_finish(void);

/** \brief   Submit a primitive of the current list type.
    \ingroup pvr_list_mgmt

    Note that any values submitted in this fashion will go directly to the
    hardware without any sort of buffering, and submitting a primitive of the
    wrong type will quite likely ruin your scene. Note that this also will not
    work if you haven't begun any list types (i.e., all data is queued). If DMA
    is enabled, the primitive will be appended to the end of the currently
    selected list's buffer.

    \warning
    \p data must be 32-byte aligned!

    \param  data            The primitive to submit.
    \param  size            The length of the primitive, in bytes. Must be a
                            multiple of 32.

    \retval 0               On success.
    \retval -1              On error.
*/
int pvr_prim(const void *data, size_t size);

/** \defgroup pvr_direct  Direct Rendering
    \brief                API for using direct rendering with the PVR
    \ingroup              pvr_scene_mgmt

    @{
*/

/** \cond */
extern uint32_t pvr_dr_addr;
/** \endcond */

/** \brief   Obtain the target address for Direct Rendering.

    Note that you're not expected to pass any argument. The macro can take
    arguments for compatibility reasons and will ignore them.

    \return                 A write-only destination address where a primitive
                            should be written to get ready to submit it to the
                            TA in DR mode.
*/
#define pvr_dr_target(...) __builtin_assume_aligned((void *)((pvr_dr_addr ^= 32)), 32)

/** \brief   Commit a primitive written into the Direct Rendering target address.

    \param  addr            The address returned by pvr_dr_target(), after you
                            have written the primitive to it.
*/
#define pvr_dr_commit(addr) sq_flush(addr)

/** \brief  Upload a 32-byte payload to the Tile Accelerator

    Upload the given payload to the Tile Accelerator. The difference with the
    Direct Rendering approach above is that the Store Queues are not used, and
    therefore can be used for anything else.

    \param  data            A pointer to the 32-byte payload.
                            The pointer must be aligned to 8 bytes.
*/
void pvr_send_to_ta(const void *data);

/** @} */

/** \brief   Submit a primitive of the given list type.
    \ingroup pvr_list_mgmt

    Data will be queued in a vertex buffer, thus one must be available for the
    list specified (will be asserted by the code).

    \param  list            The list to submit to.
    \param  data            The primitive to submit.
    \param  size            The size of the primitive in bytes. This must be a
                            multiple of 32.

    \retval 0               On success.
    \retval -1              On error.
*/
int pvr_list_prim(pvr_list_t list, const void *data, size_t size);

/** \brief   Flush the buffered data of the given list type to the TA.
    \ingroup pvr_list_mgmt

    This function is currently not implemented, and calling it will result in an
    assertion failure. It is intended to be used later in a "hybrid" mode where
    both direct and DMA TA submission is possible.

    \param  list            The list to flush.

    \retval -1              On error (it is not possible to succeed).
*/
int pvr_list_flush(pvr_list_t list);

/** \brief   Call this after you have finished submitting all data for a frame.
    \ingroup pvr_scene_mgmt

    Once this has been called, you can not submit any more data until one of the
    pvr_scene_begin() or pvr_scene_begin_rtt() functions is called again.

    \retval 0               On success.
    \retval -1              On error (no scene started).
*/
int pvr_scene_finish(void);

/** \defgroup pvr_list_cont TA List Continuation
    \brief                  Sending a scene's lists in several groups
    \ingroup                pvr_scene_mgmt

    With pvr_init_params_t::list_group_count set above 1, a scene is made of
    that many list groups. Each group has its own opaque, opaque modifier,
    translucent, translucent modifier and punch-through lists. Within a
    group, the lists work as in a scene without continuation.
    pvr_list_continue() closes the current group and starts the next through
    TA list continuation, after which every list type can be opened again.

    The PVR is started once per scene. It renders each 32x32 tile once per
    group, in group order, before moving on to the next tile:

    - The first group starts like a scene without continuation: depth
      cleared, background plane drawn.
    - Each later group keeps the depth buffer and the colour left in the tile
      by the earlier groups, and its polygons are depth-tested against them.
    - Each group sorts its own translucent list, autosorted or presorted (see
      pvr_set_group_presort()). Sorting never crosses a group boundary: all of
      a later group's polygons, opaque ones included, are drawn after all of
      an earlier group's polygons.
    - A later group's opaque polygons are shaded on their own pixels only:
      the colour left by the earlier groups, translucent blending included,
      stays everywhere else in the tile.
    - Modifier volumes act within their group: a volume shadows only the
      polygons of its own group, and doesn't affect later groups.
    - An autosorted translucent list leaves its polygons' depth in the depth
      buffer, whatever their depth write setting: later groups are depth
      tested against them. A presorted list follows the depth write setting.
      So a group whose translucent polygons must not hide what later groups
      draw (a decal or shadow drawn without depth write) has to be presorted.

    This allows, for example, opaque geometry drawn after translucent geometry
    (keeping the opaque list's deferred shading), presorted and autosorted
    translucency in one frame, or a layer with its own depth range: a
    full-screen polygon at the end of a group, with depth compare "always",
    depth write on and a far depth, resets the depth buffer and keeps the
    colour.

    A renderer that must keep the order its polygons come in (a translucent
    polygon sent before an opaque one has to stay under it) can do so without
    vertex buffers. It sends the opaque polygons to the open opaque list as
    they come and sets the translucent and punch-through ones aside. When
    enough are set aside, it closes the opaque list, sends them in the
    group's translucent and punch-through lists and calls
    pvr_list_continue(): the opaque list can be opened again, and the
    polygons it gets from then on are drawn after the ones just sent.

    \code
    pvr_scene_begin();

    pvr_list_begin(PVR_LIST_OP_POLY);
    // opaque polygons, as they come
    pvr_list_finish();

    pvr_list_begin(PVR_LIST_TR_POLY);
    // the translucent polygons set aside so far
    pvr_list_finish();

    pvr_list_continue();

    pvr_list_begin(PVR_LIST_OP_POLY);
    // more opaque polygons, drawn after the translucent ones above
    pvr_list_finish();

    pvr_scene_finish();
    \endcode

    A scene can do this list_group_count - 1 times; what is set aside after
    that has to wait for the end of the scene. To keep the order within a
    translucent list too, presort it (pvr_set_group_presort()).

    The tile is written out to the frame buffer (or texture) only after its
    last group. If a scene calls pvr_list_continue() fewer than
    list_group_count - 1 times, pvr_scene_finish() submits the remaining groups
    empty. Render-to-texture scenes (pvr_scene_begin_rtt()) work with groups
    the same way.

    Each group can have its own bin sizes (pvr_init_params_t::list_groups),
    including lists that only some groups use.

    With vertex DMA, pvr_list_continue() sends the group's lists that have a
    vertex buffer (pvr_set_vertbuf()) to the TA by DMA, all in one go, and
    returns once the DMA has started: the next group can be collected, or
    anything else done, while it runs. Lists with and without a vertex
    buffer can be mixed in a group. The next list submitted directly, and the
    next pvr_list_continue() or pvr_scene_finish(), wait for the group to
    reach the TA first.

    How it works: the region array (tile matrix) holds list_group_count
    consecutive entries per tile. Bit 30 of an entry's control word keeps
    the depth and colour from the previous entry (no depth clear, no
    background plane), bit 29 presorts its translucent list, and bit 28
    keeps the tile on chip after the entry. Between groups, the list-done
    interrupts of the finished group point TA_OL_BASE at the next group's
    object pointer bins, set the group's bin sizes (TA_ALLOC_CTRL) and write
    TA_LIST_CONT; overflow bins are shared by all groups. A scene without
    list groups takes the same path, as a scene of one group.

    Measured on hardware, with and without FSAA:
    - Bit 28 = 1 means "don't write the tile out". KOS sets it on every entry
      of a tile but the last. Cleared on every entry, the picture is still
      right, but a two-group 640x480 frame took 11.8 ms instead of 3.7 ms
      (23.5 ms instead of 7.0 ms with FSAA). Set on a tile's last entry
      too, the tile is not written out; on the array's last entry, the
      render never finishes (no render-done interrupt).
    - TA_OL_BASE must move: without it, the next group's object lists
      overwrite the earlier group's first bins and its geometry is lost.
    - Waiting for the list-done interrupts before TA_LIST_CONT was not
      needed in the test (1500 frames of a heavy group, TA_LIST_CONT written
      while the TA was still binning, no difference). KOS writes it from
      those interrupts anyway: after a group of 400 large polygons, the next
      list submitted directly waited 20 us for it (25 us with FSAA).
    - Bit 30 = 0 on a later entry doesn't only clear the depth: the tile
      starts over from the background plane, and everything the earlier
      groups drew in it is lost. So there's no depth-only clear between
      groups; use the full-screen polygon described above.

    @{
*/

/** \brief   Close the current list group and start the next one.

    Closes the open list, submits blank lists for the group's lists that
    weren't submitted in it, starts the DMA of its lists collected in RAM
    (vertex DMA), and has the TA move on to the next group with TA list
    continuation (TA_LIST_CONT) once it has taken them all. After this call,
    every list type the next group has bins for can be opened again.

    This doesn't wait for the DMA or for the TA: the next list submitted
    directly does, and so does the next call of this or pvr_scene_finish().

    \retval 0               On success.
    \retval -1              If the scene is already in its last group.

    \sa pvr_init_params_t::list_group_count
*/
int pvr_list_continue(void);

/** @} */

/** \brief   Block the caller until the PVR system is ready for another frame to
             be submitted.
    \ingroup pvr_scene_mgmt

    The PVR system allocates enough space for two frames: one in data collection
    mode, and another in rendering mode. If a frame is currently rendering, and
    another frame has already been closed, then the caller cannot do anything
    else until the rendering frame completes. Note also that the new frame
    cannot be activated except during a vertical blanking period, so this
    essentially waits until a rendered frame is complete and a vertical blank
    happens.

    \retval 0               On success. A new scene can be started now.
    \retval -1              On error. Something is probably very wrong...
*/
int pvr_wait_ready(void);

/** \brief   Check if the PVR system is ready for another frame to be submitted.
    \ingroup pvr_scene_mgmt

    \retval 0               If the PVR is ready for a new scene. You must call
                            pvr_wait_ready() afterwards, before starting a new
                            scene.
    \retval -1              If the PVR is not ready for a new scene yet.
*/
int pvr_check_ready(void);

/** \brief   Block the caller until the PVR has finished rendering the previous
             frame.
    \ingroup pvr_scene_mgmt

    This function can be used to wait until the PVR is done rendering a previous
    scene. This can be useful for instance to make sure that the PVR is done
    using textures that have to be updated, before updating those.

    \retval 0               On success.
    \retval -1              On error. Something is probably very wrong...
*/
int pvr_wait_render_done(void);


/* Primitive handling ************************************************/

/** \defgroup pvr_primitives_compilation Compilation
    \brief                               API for compiling primitive contexts
                                         into headers
    \ingroup pvr_ctx
*/

/** \brief   Compile a polygon context into a polygon header.
    \ingroup pvr_primitives_compilation

    This function compiles a pvr_poly_cxt_t into the form needed by the hardware
    for rendering. This is for use with normal polygon headers.

    \param  dst             Where to store the compiled header.
    \param  src             The context to compile.
*/
void pvr_poly_compile(pvr_poly_hdr_t *dst, const pvr_poly_cxt_t *src);

/** \defgroup pvr_ctx_init     Initialization
    \brief                     Functions for initializing PVR polygon contexts
    \ingroup                   pvr_ctx
*/

/** \brief   Fill in a polygon context for non-textured polygons.
    \ingroup pvr_ctx_init

    This function fills in a pvr_poly_cxt_t with default parameters appropriate
    for rendering a non-textured polygon in the given list.

    \param  dst             Where to store the polygon context.
    \param  list            The primitive list to be used.
*/
void pvr_poly_cxt_col(pvr_poly_cxt_t *dst, pvr_list_t list);

/** \brief   Fill in a polygon context for a textured polygon.
    \ingroup pvr_ctx_init

    This function fills in a pvr_poly_cxt_t with default parameters appropriate
    for rendering a textured polygon in the given list.

    \param  dst             Where to store the polygon context.
    \param  list            The primitive list to be used.
    \param  textureformat   The format of the texture used.
    \param  tw              The width of the texture, in pixels.
    \param  th              The height of the texture, in pixels.
    \param  textureaddr     A pointer to the texture.
    \param  filtering       The type of filtering to use.

    \see    pvr_txr_fmts
*/
void pvr_poly_cxt_txr(pvr_poly_cxt_t *dst, pvr_list_t list,
                      int textureformat, int tw, int th, pvr_ptr_t textureaddr,
                      pvr_filter_mode_t filtering);

/** \brief   Compile a sprite context into a sprite header.
    \ingroup pvr_primitives_compilation

    This function compiles a pvr_sprite_cxt_t into the form needed by the
    hardware for rendering. This is for use with sprite headers.

    \param  dst             Where to store the compiled header.
    \param  src             The context to compile.
*/
void pvr_sprite_compile(pvr_sprite_hdr_t *dst,
                        const pvr_sprite_cxt_t *src);

/** \brief   Fill in a sprite context for non-textured sprites.
    \ingroup pvr_ctx_init

    This function fills in a pvr_sprite_cxt_t with default parameters
    appropriate for rendering a non-textured sprite in the given list.

    \param  dst             Where to store the sprite context.
    \param  list            The primitive list to be used.
*/
void pvr_sprite_cxt_col(pvr_sprite_cxt_t *dst, pvr_list_t list);

/** \brief   Fill in a sprite context for a textured sprite.
    \ingroup pvr_ctx_init

    This function fills in a pvr_sprite_cxt_t with default parameters
    appropriate for rendering a textured sprite in the given list.

    \param  dst             Where to store the sprite context.
    \param  list            The primitive list to be used.
    \param  textureformat   The format of the texture used.
    \param  tw              The width of the texture, in pixels.
    \param  th              The height of the texture, in pixels.
    \param  textureaddr     A pointer to the texture.
    \param  filtering       The type of filtering to use.

    \see    pvr_txr_fmts
*/
void pvr_sprite_cxt_txr(pvr_sprite_cxt_t *dst, pvr_list_t list,
                        int textureformat, int tw, int th, pvr_ptr_t textureaddr,
                        pvr_filter_mode_t filtering);

/** \brief   Create a modifier volume header.
    \ingroup pvr_primitives_compilation

    This function fills in a modifier volume header with the parameters
    specified. Note that unlike for polygons and sprites, there is no context
    step for modifiers.

    \param  dst             Where to store the modifier header.
    \param  list            The primitive list to be used.
    \param  mode            The mode for this modifier.
    \param  cull            The culling mode to use.

    \see    pvr_mod_modes
    \see    pvr_cull_modes
*/
void pvr_mod_compile(pvr_mod_hdr_t *dst, pvr_list_t list, uint32_t mode,
                     uint32_t cull);

/** \brief   Compile a polygon context into a polygon header that is affected by
             modifier volumes.
    \ingroup pvr_primitives_compilation

    This function works pretty similarly to pvr_poly_compile(), but compiles
    into the header type that is affected by a modifier volume. The context
    should have been created with either pvr_poly_cxt_col_mod() or
    pvr_poly_cxt_txr_mod().

    \param  dst             Where to store the compiled header.
    \param  src             The context to compile.
*/
void pvr_poly_mod_compile(pvr_poly_mod_hdr_t *dst, const pvr_poly_cxt_t *src);

/** \brief   Fill in a polygon context for non-textured polygons affected by a
             modifier volume.
    \ingroup pvr_ctx_init

    This function fills in a pvr_poly_cxt_t with default parameters appropriate
    for rendering a non-textured polygon in the given list that will be affected
    by modifier volumes.

    \param  dst             Where to store the polygon context.
    \param  list            The primitive list to be used.
*/
void pvr_poly_cxt_col_mod(pvr_poly_cxt_t *dst, pvr_list_t list);

/** \brief   Fill in a polygon context for a textured polygon affected by
             modifier volumes.
    \ingroup pvr_ctx_init

    This function fills in a pvr_poly_cxt_t with default parameters appropriate
    for rendering a textured polygon in the given list and being affected by
    modifier volumes.

    \param  dst             Where to store the polygon context.
    \param  list            The primitive list to be used.
    \param  textureformat   The format of the texture used (outside).
    \param  tw              The width of the texture, in pixels (outside).
    \param  th              The height of the texture, in pixels (outside).
    \param  textureaddr     A pointer to the texture (outside).
    \param  filtering       The type of filtering to use (outside).
    \param  textureformat2  The format of the texture used (inside).
    \param  tw2             The width of the texture, in pixels (inside).
    \param  th2             The height of the texture, in pixels (inside).
    \param  textureaddr2    A pointer to the texture (inside).
    \param  filtering2      The type of filtering to use (inside).

    \see    pvr_txr_fmts
*/
void pvr_poly_cxt_txr_mod(pvr_poly_cxt_t *dst, pvr_list_t list,
                          int textureformat, int tw, int th,
                          pvr_ptr_t textureaddr, pvr_filter_mode_t filtering,
                          int textureformat2, int tw2, int th2,
                          pvr_ptr_t textureaddr2, pvr_filter_mode_t filtering2);

/** \brief   Get a pointer to the front buffer.
    \ingroup pvr_txr_mgmt

    This function can be used to retrieve a pointer to the front buffer, aka.
    the last fully rendered buffer that is either being displayed right now,
    or is queued to be displayed.

    Note that the frame buffers lie in 32-bit memory, while textures lie in
    64-bit memory. The address returned will point to 64-bit memory, but the
    front buffer cannot be used directly as a regular texture.

    \return                 A pointer to the front buffer.
*/
pvr_ptr_t pvr_get_front_buffer(void);

/** \brief   Get a pointer to the back buffer.
    \ingroup pvr_txr_mgmt

    This function can be used to retrieve a pointer to the back buffer, aka.
    the frame buffer that will be rendered to.

    Note that the frame buffers lie in 32-bit memory, while textures lie in
    64-bit memory. The address returned will point to 64-bit memory, but the
    back buffer cannot be used directly as a regular texture.

    \return                 A pointer to the back buffer.
*/
pvr_ptr_t pvr_get_back_buffer(void);

/*********************************************************************/

#include "pvr/pvr_regs.h"
#include "pvr/pvr2.h"
#include "pvr/pvr_misc.h"
#include "pvr/pvr_dma.h"
#include "pvr/pvr_fog.h"
#include "pvr/pvr_pal.h"
#include "pvr/pvr_txr.h"
#include "pvr/pvr_legacy.h"

__END_DECLS

#endif  /* __DC_PVR_H */
