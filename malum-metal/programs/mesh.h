/* Mesh draws for MalumMaliMetal (mesh.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include "air_metal.h"
#import <Metal/Metal.h>

/*
 * Object and mesh functions are kernels that work on one buffer (RWA_GEOMETRY_BUFFER in the library, which says what is in
 * it). A mesh draw is a dispatch of the object function on malum_mesh_objects(), then for each malum_mesh_next() a dispatch
 * of the mesh function in one row and an ordinary draw of all primitives there is room for.
 */
struct malum_mesh_draw {
    id device;
    struct rwa_geometry object, mesh; /* object.stage 0: no object function */
    unsigned grid[3];                 /* threadgroups of the first of the two */
    id objects;                       /* malum_mesh_objects(), once the GPU is done with it */
    /* how far malum_mesh_next() is: the threadgroup of the object function, and in the grid it asked for */
    uint64_t at, within;
};

/* Of the threadgroups an object function may ask for: Metal's number for these GPUs */
enum { MALUM_MESH_GRID_MAX = 1024 };

/* nil if the grid is empty or there is no memory */
id malum_mesh_objects(const struct malum_mesh_draw *draw);
/* The next part of the draw and its number of threadgroups, nil after the last one */
id malum_mesh_next(struct malum_mesh_draw *draw, unsigned *threadgroups);
