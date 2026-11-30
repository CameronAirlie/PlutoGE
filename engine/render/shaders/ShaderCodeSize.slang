// Code size policy for loops whose bodies are large inlined functions (docs/dev/rendering-performance.md "Shader size").
//
// Slang inlines every call, so a function called from N places, or from an unrolled loop of N iterations, appears N
// times in the SPIR-V, and the driver compiles every copy for every pipeline that uses the shader. Surface shaders
// (BasicLit and the shaders built on it) are compiled into many pipelines, once per specialisation, and each compile
// is on some load's critical path: they keep such loops rolled, with one copy of the body.
//
// A single-purpose pass compiled into one or two pipelines that runs the loop for every pixel can prefer speed: it
// defines PLUTO_UNROLL_LARGE_LOOPS before including BasicLit.slang. Measure before choosing: a rolled loop is not
// always slower (the deferred probe resolve was faster rolled), and an unrolled one is never smaller.
#ifndef PLUTO_SHADER_CODE_SIZE_SLANG
#define PLUTO_SHADER_CODE_SIZE_SLANG

#ifdef PLUTO_UNROLL_LARGE_LOOPS
#define PLUTO_LARGE_LOOP [ForceUnroll]
#else
#define PLUTO_LARGE_LOOP [loop]
#endif

#endif
