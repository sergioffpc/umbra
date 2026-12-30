# Papers

This reading list explains how a modern path tracer works, and each technique umbra uses or plans.
It runs from the basics to the state of the art, in 13 levels. Each level assumes the ones before it.
`docs/references.md` lists the venues, courses, studios and books; this list holds the papers.

- The spine is *Physically Based Rendering*, 4th edition, by Pharr, Jakob and Humphreys,
  free at [pbr-book.org](https://pbr-book.org/4ed/contents). Each level names its chapters.
- Levels 1 to 6 explain what umbra does. Levels 7 to 13 explain the [roadmap](../ROADMAP.md).
- *code* in the last column marks a paper that umbra's own comments cite, with the file.
- Each link is a DOI confirmed through Crossref, or a page checked on the verification date below.
  Entries marked *(unverified)* could not be confirmed on that date.
- The papers stay with their publishers. The list links to them and holds no copies.

## Level 1: foundations

A ray, an intersection, a color; then the right question: how much light reaches this point from
this direction. Kajiya's rendering equation is what all of umbra estimates. PBRT, chapters 1 to 4.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 1 | Christensen and Jarosz, [*The Path to Path-Traced Movies*](https://doi.org/10.1561/9781680832112), Foundations and Trends in Computer Graphics and Vision 10(2), 2016 | The map: why studios moved from REYES to path tracing | umbra is such a renderer |
| 2 | Shirley, [*Ray Tracing in One Weekend*](https://raytracing.github.io/), the series of three books | A ray tracer written in a weekend: intuition before theory | |
| 3 | Appel, [*Some Techniques for Shading Machine Renderings of Solids*](https://doi.org/10.1145/1468075.1468082), AFIPS 1968 | The first ray cast: one ray per pixel, to the first surface | The camera rays |
| 4 | Whitted, [*An Improved Illumination Model for Shaded Display*](https://doi.org/10.1145/358876.358882), CACM 23(6), 1980 | Recursive rays: shadows, reflection, refraction | The recursion the wavefront unrolls |
| 5 | Nicodemus et al., [*Geometrical Considerations and Nomenclature for Reflectance*](https://doi.org/10.6028/NBS.MONO.160), NBS Monograph 160, 1977 | The BRDF and radiance, defined with rigor | The unit types (nits, sr) |
| 6 | Kajiya, [*The Rendering Equation*](https://doi.org/10.1145/15886.15902), SIGGRAPH 1986 | The equation every path tracer estimates, and path tracing as its Monte Carlo solution | code: `backend/integrator/direct_light.h`, `frontend/delegate/material.h` |
| 7 | Goldberg, [*What Every Computer Scientist Should Know About Floating-Point Arithmetic*](https://doi.org/10.1145/103162.103163), ACM Computing Surveys 23(1), 1991 | A path tracer lives on floats: denormals, NaN, cancellation | code: `base/thread/floating_point.h` |

## Level 2: Monte Carlo

Kajiya's equation has no closed form. It is estimated with random samples, and the noise is the
variance. This level lowers the variance without bias. PBRT, chapters 2 and 13.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 8 | Arvo and Kirk, [*Particle Transport and Image Synthesis*](https://doi.org/10.1145/97880.97886), SIGGRAPH 1990 | Russian roulette ends paths without bias | code: `backend/integrator/path_throughput.h` |
| 9 | Shirley, Wang and Zimmerman, [*Monte Carlo Techniques for Direct Lighting Calculations*](https://doi.org/10.1145/226150.226151), TOG 15(1), 1996 | Next event estimation: sampling lights by area, and one light among many | code: `backend/integrator/direct_light.h`, `backend/light/light_sampling.h` |
| 10 | Veach and Guibas, [*Optimally Combining Sampling Techniques for Monte Carlo Rendering*](https://doi.org/10.1145/218380.218498), SIGGRAPH 1995 | Multiple importance sampling and the balance heuristic. The most important paper of the list | code: `backend/density/mis_weight.h`, `path_throughput.h` |
| 11 | Veach, [*Robust Monte Carlo Methods for Light Transport Simulation*](https://graphics.stanford.edu/papers/veach_thesis/), PhD thesis, Stanford, 1997 | Path space and its measures. Read chapters 3, 8 and 9 | ADR 0068 |

## Level 3: samples and the pixel filter

Well spread random numbers lower the noise at no cost. umbra uses progressive PMJ02 sequences and a
pixel filter sampled by importance. PBRT, chapters 5.4 and 8.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 12 | Cook, [*Stochastic Sampling in Computer Graphics*](https://doi.org/10.1145/7529.8927), TOG 5(1), 1986 | Jittering trades aliasing for noise | |
| 13 | Mitchell and Netravali, [*Reconstruction Filters in Computer Graphics*](https://doi.org/10.1145/378456.378514), SIGGRAPH 1988 | How a pixel weighs its samples | The pixel filter |
| 14 | Harris, [*On the Use of Windows for Harmonic Analysis with the Discrete Fourier Transform*](https://doi.org/10.1109/PROC.1978.10837), Proc. IEEE 66(1), 1978 | The Blackman-Harris window, umbra's filter | code: `backend/pixel/pixel_filter.h`, `pixel_filter_cumulative.h` |
| 15 | Ernst, Stamminger and Greiner, [*Filter Importance Sampling*](https://doi.org/10.1109/RT.2006.280210), IEEE RT 2006 | Samples drawn from the filter, each of weight 1 | code: `backend/pixel/pixel_filter.h` |
| 16 | Keller, [*Quasi-Monte Carlo Image Synthesis in a Nutshell*](https://doi.org/10.1007/978-3-642-41095-6_8), MCQMC 2012 | Low-discrepancy sequences: Halton, Sobol, (t, s) | |
| 17 | Christensen, Kensler and Kilpatrick, [*Progressive Multi-Jittered Sample Sequences*](https://doi.org/10.1111/cgf.13472), CGF 37(4), 2018 | The PMJ02 sequences, good at every prefix | code: `backend/sampler/sampler.h` |
| 18 | Helmer, Christensen and Kensler, [*Stochastic Generation of (t, s) Sample Sequences*](https://doi.org/10.2312/sr.20211287), EGSR 2021 | How OpenQMC generates them | code: `backend/sampler/sampler.h` |
| 19 | Belcour and Heitz, [*Lessons Learned and Improvements when Building Screen-Space Samplers with Blue-Noise Error Distribution*](https://doi.org/10.1145/3450623.3464645), SIGGRAPH 2021 Talks | Error spread as blue noise, which the eye and the denoiser tolerate | code: `backend/sampler/sampler.h` |

## Level 4: camera and motion

Each ray samples the lens and the shutter too. Depth of field and motion blur come from that.
PBRT, chapter 5.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 20 | Cook, Porter and Carpenter, [*Distributed Ray Tracing*](https://doi.org/10.1145/964965.808590), SIGGRAPH 1984 | Rays spread over time, the lens and the light's area | code: `backend/camera/camera_rays.h` |
| 21 | Shirley and Chiu, [*A Low Distortion Map Between Disk and Square*](https://doi.org/10.1080/10867651.1997.10487479), JGT 2(3), 1997 | Samples taken from the square to the aperture, evenly | code: `backend/camera/camera_rays.h` |
| 22 | Duff et al., [*Building an Orthonormal Basis, Revisited*](https://jcgt.org/published/0006/01/01/), JCGT 6(1), 2017 | Each point's local frame, with no singularity | code: `base/math/direction.h` |
| 23 | Shoemake, [*Animating Rotation with Quaternion Curves*](https://doi.org/10.1145/325165.325242), SIGGRAPH 1985 | Slerp between the shutter's time steps | code: `base/math/rotation.h`, `frontend/delegate/motion.h` |
| 24 | Kolb, Mitchell and Hanrahan, [*A Realistic Camera Model for Computer Graphics*](https://doi.org/10.1145/218380.218463), SIGGRAPH 1995 | Rays traced through a real lens, from its prescription | Roadmap 0.12.0, ADR 0049 |
| 25 | Peleg, Ben-Ezra and Pritch, [*Omnistereo: Panoramic Stereo Imaging*](https://doi.org/10.1109/34.910880), IEEE PAMI 23(3), 2001 | The geometry of omni-directional stereo | Roadmap 0.12.0 |

## Level 5: color and spectrum

umbra takes ACEScg colors and carries light by wavelength. It needs the eye's integral of a
spectrum, the step from RGB to a spectrum, and four wavelengths per path. PBRT, chapters 4.4 to 4.6.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 26 | CIE, [*Colorimetry*](https://doi.org/10.25039/TR.015.2018), CIE 015:2018, 4th edition | The standard observer, XYZ and chromaticities | code: `spectrum/observer.h`, `base/colorimetry/colorimetry.h` |
| 27 | Judd, MacAdam and Wyszecki, [*Spectral Distribution of Typical Daylight as a Function of Correlated Color Temperature*](https://doi.org/10.1364/JOSA.54.001031), JOSA 54(8), 1964 | The components S₀, S₁ and S₂ of the D illuminants | code: `spectrum/observer.h` |
| 28 | AMPAS, [*ACEScg*](https://docs.acescentral.com/specifications/acescg/), S-2014-004 | The working space: primaries, white, matrices | code: `base/colorimetry/colorimetry.h`, ADR 0007 |
| 29 | Smits, [*An RGB-to-Spectrum Conversion for Reflectances*](https://doi.org/10.1080/10867651.1999.10487511), JGT 4(4), 1999 | The first practical uplift, and why it is hard | |
| 30 | Jakob and Hanika, [*A Low-Dimensional Function Space for Efficient Spectral Upsampling*](https://doi.org/10.1111/cgf.13626), CGF 38(2), 2019 | umbra's uplift: sigmoid polynomials in a table | code: `spectrum/uplift.h`, `uplift_solver.h` |
| 31 | Marquardt, [*An Algorithm for Least-Squares Estimation of Nonlinear Parameters*](https://doi.org/10.1137/0111030), SIAM J. 11(2), 1963 | The damped step that solves that table | code: `spectrum/uplift_solver.h` |
| 32 | Wilkie et al., [*Hero Wavelength Spectral Sampling*](https://doi.org/10.1111/cgf.12419), CGF 33(4), 2014 | A hero wavelength and three rotated ones, weighed by MIS | code: `spectrum/wavelengths.h`, `density/hero_ratios.h`, ADR 0050 |
| 33 | Fascione et al., [*Manuka: A Batch-Shading Architecture for Spectral Path Tracing in Movie Production*](https://doi.org/10.1145/3182161), TOG 37(3), 2018 | A whole spectral production renderer, umbra's closest relative | ADR 0007, 0045 |

## Level 6: acceleration and execution

umbra builds no BVH of its own: Embree and OptiX build theirs. This level explains what they do, and
why umbra runs paths in waves. PBRT, chapters 6.8, 7 and 15.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 34 | Kay and Kajiya, [*Ray Tracing Complex Scenes*](https://doi.org/10.1145/15886.15916), SIGGRAPH 1986 | Bounding volumes by slabs: the ray-box test of every BVH | |
| 35 | MacDonald and Booth, [*Heuristics for Ray Tracing Using Space Subdivision*](https://doi.org/10.1007/BF01911006), The Visual Computer 6(3), 1990 | The surface area heuristic | code: `device/memory/accel_update.h` |
| 36 | Möller and Trumbore, [*Fast, Minimum Storage Ray-Triangle Intersection*](https://doi.org/10.1080/10867651.1997.10487468), JGT 2(1), 1997 | The classic ray-triangle test | Inside Embree and OptiX |
| 37 | Woop, Benthin and Wald, [*Watertight Ray/Triangle Intersection*](https://jcgt.org/published/0002/01/05/), JCGT 2(1), 2013 | No ray slips between neighboring triangles | Inside Embree |
| 38 | Wächter and Binder, [*A Fast and Robust Method for Avoiding Self-Intersection*](https://doi.org/10.1007/978-1-4842-4427-2_6), Ray Tracing Gems, 2019 | The next ray does not hit the surface it leaves | The secondary rays' offset |
| 39 | Wald, Boulos and Shirley, [*Ray Tracing Deformable Scenes Using Dynamic Bounding Volume Hierarchies*](https://doi.org/10.1145/1189762.1206075), TOG 26(1), 2007 | Refit or rebuild when geometry deforms | code: `device/memory/accel_update.h` |
| 40 | Aila and Laine, [*Understanding the Efficiency of Ray Traversal on GPUs*](https://doi.org/10.1145/1572769.1572792), HPG 2009 | Why divergence costs a GPU its speed | `device/gpu` |
| 41 | Parker et al., [*OptiX: A General Purpose Ray Tracing Engine*](https://doi.org/10.1145/1778765.1778803), TOG 29(4), 2010 | The GPU's programmable pipeline: raygen, hit, miss, SBT | code: `device/gpu/backend/pipeline.h` |
| 42 | Laine, Karras and Aila, [*Megakernels Considered Harmful: Wavefront Path Tracing on GPUs*](https://doi.org/10.1145/2492045.2492060), HPG 2013 | The path tracer split into stages with queues | ADR 0011, `render/backend/integrator` |
| 43 | Eisenacher et al., [*Sorted Deferred Shading for Production Path Tracing*](https://doi.org/10.1111/cgf.12158), CGF 32(4), 2013 | Rays sorted for coherent memory in huge scenes | The wavefront on the CPU |
| 44 | Wald et al., [*Embree: A Kernel Framework for Efficient CPU Ray Tracing*](https://doi.org/10.1145/2601097.2601199), TOG 33(4), 2014 | The CPU device's SIMD kernels and their API | code: `device/cpu/trace.h` |
| 45 | Lee et al., [*Vectorized Production Path Tracing*](https://doi.org/10.1145/3105762.3105768), HPG 2017 | MoonRay: a production path tracer vectorized with ISPC | ADR 0071, `device/cpu` |
| 46 | Polychronopoulos and Kuck, [*Guided Self-Scheduling*](https://doi.org/10.1109/TC.1987.5009495), IEEE Trans. Computers, 1987; Hummel, Schonberg and Flynn, [*Factoring*](https://doi.org/10.1145/135226.135232), CACM, 1992 | Zones that shrink, so no device ends last | code: `contract/pass/share_by_rate.h`, ADR 0094 |

## Level 7: production geometry

Film scenes are subdivision surfaces, displaced, with hair and textures per face. umbra dices them
in the sync, by their size on screen (ADR 0016).

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 47 | Catmull and Clark, [*Recursively Generated B-spline Surfaces on Arbitrary Topological Meshes*](https://doi.org/10.1016/0010-4485(78)90110-0), CAD 10(6), 1978 | The face, edge and vertex rules for quads | code: `frontend/subdivision/subdivision.h` |
| 48 | Loop, [*Smooth Subdivision Surfaces Based on Triangles*](https://www.microsoft.com/en-us/research/publication/smooth-subdivision-surfaces-based-on-triangles/), M.S. thesis, Utah, 1987 *(unverified)* | The same idea for triangles | code: `frontend/subdivision/subdivision.h` |
| 49 | DeRose, Kass and Truong, [*Subdivision Surfaces in Character Animation*](https://doi.org/10.1145/280814.280826), SIGGRAPH 1998 | Semi-sharp creases, in Pixar's characters | code: `frontend/subdivision/subdivision.h` |
| 50 | Cook, Carpenter and Catmull, [*The Reyes Image Rendering Architecture*](https://doi.org/10.1145/37402.37414), SIGGRAPH 1987 | Dicing into pixel-sized micropolygons, and displacing them | ADR 0016, roadmap 0.10.0 |
| 51 | Nießner et al., [*Feature-Adaptive GPU Rendering of Catmull-Clark Subdivision Surfaces*](https://doi.org/10.1145/2077341.2077347), TOG 31(1), 2012 | The adaptive subdivision OpenSubdiv stands on | The OpenSubdiv umbra calls |
| 52 | Burley and Lacewell, [*Ptex: Per-Face Texture Mapping for Production Rendering*](https://doi.org/10.1111/j.1467-8659.2008.01253.x), CGF 27(4), 2008 | Textures per face, with no UVs | Roadmap 0.9.0 |
| 53 | Woop et al., [*Exploiting Local Orientation Similarity for Efficient Ray Traversal of Hair and Fur*](https://doi.org/10.2312/hpg.20141092), HPG 2014 | Thin curves traced fast, as Embree does | Roadmap 0.10.0 |

## Level 8: materials

umbra shades every surface as matte. 0.9.0 brings material networks through OSL. Almost every
modern material is a sum of microfacet lobes. PBRT, chapters 9 and 10.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 54 | Cook and Torrance, [*A Reflectance Model for Computer Graphics*](https://doi.org/10.1145/357290.357293), TOG 1(1), 1982 | The first microfacet model with Fresnel | |
| 55 | Oren and Nayar, [*Generalization of Lambert's Reflectance Model*](https://doi.org/10.1145/192161.192213), SIGGRAPH 1994 | The rough diffuse of V-shaped facets | code: `frontend/delegate/material.h` |
| 56 | Walter et al., [*Microfacet Models for Refraction through Rough Surfaces*](https://doi.org/10.2312/EGWR/EGSR07/195-206), EGSR 2007 | The GGX distribution, and rough refraction | Roadmap 0.9.0 |
| 57 | Heitz, [*Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs*](https://jcgt.org/published/0003/02/03/), JCGT 3(2), 2014 | The G term, explained | Roadmap 0.9.0 |
| 58 | Burley, [*Physically-Based Shading at Disney*](https://www.disneyanimation.com/publications/physically-based-shading-at-disney/), SIGGRAPH 2012 Course | Parameters artists understand, on top of physics | Roadmap 0.9.0 |
| 59 | Gritz et al., [*Open Shading Language*](https://doi.org/10.1145/1837026.1837070), SIGGRAPH 2010 Talks | Shaders return closures, and the renderer samples them | Roadmap 0.9.0 |
| 60 | Smythe and Stone, [*MaterialX: An Open Standard for Network-Based CG Object Looks*](https://materialx.org/Specification.html), v1.39 | The material networks that reach umbra through Hydra | code: `frontend/delegate/material.h`, ADR 0008 |
| 61 | Schüssler et al., [*Microfacet-based Normal Mapping for Robust Monte Carlo Path Tracing*](https://doi.org/10.1145/3130800.3130806), TOG 36(6), 2017 | Normal maps with no lost energy and no black spots | Roadmap 0.9.0 |
| 62 | Enderton et al., [*Stochastic Transparency*](https://doi.org/10.1145/1730804.1730830), I3D 2010 | Opacity decided per sample, not blended | ADR 0047, roadmap 0.9.0 |
| 63 | Hanika, [*Hacking the Shadow Terminator*](https://doi.org/10.1007/978-1-4842-7185-8_4), Ray Tracing Gems II, 2021 | The jagged shadow of low-polygon meshes, smoothed | Roadmap 0.9.0 |

## Level 9: lights

With one light, next event estimation suffices. With thousands of emitters, choosing the light is
the problem. PBRT, chapter 12.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 64 | Walter et al., [*Lightcuts: A Scalable Approach to Illumination*](https://doi.org/10.1145/1073204.1073318), SIGGRAPH 2005 | Lights grouped in a tree, cut where the error is small | The idea of light trees |
| 65 | Conty Estevez and Kulla, [*Importance Sampling of Many Lights with Adaptive Tree Splitting*](https://doi.org/10.1145/3233305), HPG 2018 | The stochastic light tree of production | Roadmap 0.10.0 |
| 66 | Talbot, Cline and Egbert, [*Importance Resampling for Global Illumination*](https://doi.org/10.2312/EGWR/EGSR05/139-146), EGSR 2005 | Sample cheaply, then choose again well | The ground of ReSTIR |
| 67 | Bitterli et al., [*Spatiotemporal Reservoir Resampling for Real-Time Ray Tracing with Dynamic Direct Lighting*](https://doi.org/10.1145/3386569.3392481), TOG 39(4), 2020 | Millions of lights through reservoirs shared across pixels | |
| 68 | Bitterli et al., [*Portal-Masked Environment Map Sampling*](https://doi.org/10.1111/cgf.12674), CGF 34(4), 2015 | The dome light seen through the windows only | Roadmap 0.15.0 |
| 69 | Hošek and Wilkie, [*An Analytic Model for Full Spectral Sky-Dome Radiance*](https://doi.org/10.1145/2185520.2185591), TOG 31(4), 2012 | A physical, spectral sky | Roadmap 0.15.0 |
| 70 | ANSI/IES LM-63, *Standard File Format for the Electronic Transfer of Photometric Data*, a paid standard with no stable link | The format of IES profiles | Roadmap 0.15.0, `frontend/ies` |

## Level 10: media, skin and hair

Smoke, clouds, skin and hair scatter light inside. A path then has vertices in the middle of space.
PBRT, chapters 11 and 14.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 71 | Novák et al., [*Monte Carlo Methods for Volumetric Light Transport Simulation*](https://doi.org/10.1111/cgf.13383), CGF 37(2), 2018 | The state of the art in one report. Read it first | Roadmap 0.10.0 |
| 72 | Kutz et al., [*Spectral and Decomposition Tracking for Rendering Heterogeneous Volumes*](https://doi.org/10.1145/3072959.3073665), TOG 36(4), 2017 | Volumes with coefficients per wavelength, as the hero wavelength needs | Roadmap 0.10.0 |
| 73 | Museth, [*VDB: High-Resolution Sparse Volumes with Dynamic Topology*](https://doi.org/10.1145/2487228.2487235), TOG 32(3), 2013 | The sparse tree that OpenVDB stores volumes in | code: `base/bridge/openvdb/openvdb.h` |
| 74 | Jensen et al., [*A Practical Model for Subsurface Light Transport*](https://doi.org/10.1145/383259.383319), SIGGRAPH 2001 | The dipole, which the random walk replaces | |
| 75 | Chiang, Kutz and Burley, [*Practical and Controllable Subsurface Scattering for Production Path Tracing*](https://doi.org/10.1145/2897839.2927433), SIGGRAPH 2016 Talks | The random walk of production | Roadmap 0.9.0 |
| 76 | Marschner et al., [*Light Scattering from Human Hair Fibers*](https://doi.org/10.1145/1201775.882345), TOG 22(3), 2003 | The R, TT and TRT lobes of a fiber | Roadmap 0.10.0 |
| 77 | Chiang et al., [*A Practical and Controllable Hair and Fur Model for Production Path Tracing*](https://doi.org/10.1111/cgf.12830), CGF 35(2), 2016 | The hair model of PBRT and of production renderers | Roadmap 0.10.0 |

## Level 11: hard transport

Caustics through glass and light through a crack: a path tracer finds them only by chance. 0.10.0
compares three ways out: guiding the paths, joining them from both ends, or solving the refraction.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 78 | Heckbert, [*Adaptive Radiosity Textures for Bidirectional Ray Tracing*](https://doi.org/10.1145/97880.97895), SIGGRAPH 1990 | The L(S\|D)*E notation of paths, which LPEs use | ADR 0046 |
| 79 | Lafortune and Willems, *Bi-Directional Path Tracing*, Compugraphics 1993, with no DOI; Veach and Guibas, [*Bidirectional Estimators for Light Transport*](https://doi.org/10.1007/978-3-642-87825-1_11), EGWR 1994 | Paths from the camera and from the light, joined | Roadmap 0.10.0 |
| 80 | Jensen, [*Global Illumination using Photon Maps*](https://doi.org/10.1007/978-3-7091-7484-5_3), EGWR 1996 | Photons stored and gathered: cheap caustics, with bias | The ground of VCM |
| 81 | Georgiev et al., [*Light Transport Simulation with Vertex Connection and Merging*](https://doi.org/10.1145/2366145.2366211), TOG 31(6), 2012 | BDPT and photon mapping joined by MIS | Roadmap 0.10.0 |
| 82 | Hanika, Droske and Fascione, [*Manifold Next Event Estimation*](https://doi.org/10.1111/cgf.12681), CGF 34(4), 2015 | The refracted path to the light, found by Newton's method | Roadmap 0.10.0 |
| 83 | Müller, Gross and Novák, [*Practical Path Guiding for Efficient Light-Transport Simulation*](https://doi.org/10.1111/cgf.13227), CGF 36(4), 2017 | Learning, during the render, where to send rays | Roadmap 0.7.0 |
| 84 | Ruppert, Herholz and Lensch, [*Robust Fitting of Parallax-Aware Mixtures for Path Guiding*](https://doi.org/10.1145/3386569.3392421), TOG 39(4), 2020 | The method Open PGL implements | Roadmap 0.7.0, ADR 0095 |
| 85 | Schmidt and Budge, [*Simple Nested Dielectrics in Ray Traced Images*](https://doi.org/10.1080/10867651.2002.10487555), JGT 7(2), 2002 | Glass in water: the medium a ray is in | Roadmap 0.15.0 |
| 86 | Dupuy and Jakob, [*An Adaptive Parameterization for Efficient Material Acquisition and Rendering*](https://doi.org/10.1145/3272127.3275059), TOG 37(6), 2018 | Measured spectral BSDFs, compact | Roadmap 0.14.0 |

## Level 12: film, denoising and compositing

A production render is dozens of AOVs, deep pixels, mattes and variance for the compositor. Here
umbra decides when a pixel is done, cleans its noise, and splits light by path.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 87 | Zwicker et al., [*Recent Advances in Adaptive Sampling and Reconstruction for Monte Carlo Rendering*](https://doi.org/10.1111/cgf.12592), CGF 34(2), 2015 | Where to sample more, and how to reconstruct | ADR 0043, 0097, roadmap 0.11.0 |
| 88 | Chaitanya et al., [*Interactive Reconstruction of Monte Carlo Image Sequences using a Recurrent Denoising Autoencoder*](https://doi.org/10.1145/3072959.3073601), TOG 36(4), 2017 | Albedo and normal as a learned denoiser's inputs | code: `denoise/denoiser.h` |
| 89 | Bako et al., [*Kernel-Predicting Convolutional Networks for Denoising Monte Carlo Renderings*](https://doi.org/10.1145/3072959.3073708), TOG 36(4), 2017 | The production denoiser of Pixar and Disney | OIDN follows this line |
| 90 | Porter and Duff, [*Compositing Digital Images*](https://doi.org/10.1145/964965.808606), SIGGRAPH 1984 | Premultiplied alpha and *over*: the ground of holdouts | Roadmap 0.11.0, 0.13.0 |
| 91 | Lokovic and Veach, [*Deep Shadow Maps*](https://doi.org/10.1145/344779.344958), SIGGRAPH 2000 | Several depths a pixel: where deep images begin | ADR 0051 |
| 92 | Hillman, [*Theory of Deep Samples*](https://openexr.com/en/latest/TheoryDeepPixels.html), OpenEXR documentation | How OpenEXR stores and merges deep samples | Roadmap 0.13.0 |
| 93 | Friedman and Jones, [*Fully Automatic ID Mattes with Support for Motion Blur and Transparency*](https://doi.org/10.1145/2787626.2787629), SIGGRAPH 2015 Posters | Cryptomatte: ID mattes with ranked coverage | ADR 0043, roadmap 0.13.0 |
| 94 | OSL, [*Light Path Expressions*](https://github.com/AcademySoftwareFoundation/OpenShadingLanguage/wiki/OSL-Light-Path-Expressions) | Light path expressions in Heckbert's notation | ADR 0046, roadmap 0.11.0 |
| 95 | Kerbl et al., [*3D Gaussian Splatting for Real-Time Radiance Field Rendering*](https://doi.org/10.1145/3592433), TOG 42(4), 2023 | Captured scenes as Gaussians that emit light | ADR 0048, roadmap 0.15.0 |
| 96 | Moenne-Loccoz et al., [*3D Gaussian Ray Tracing: Fast Tracing of Particle Scenes*](https://doi.org/10.1145/3687934), TOG 43(6), 2024 | Rays traced against Gaussians, as a path tracer needs | Roadmap 0.15.0 |

## Level 13: production renderers and output

The whole renderers come last. Each makes choices umbra makes too, and argues for them. The list
ends with the format of the movie that `umbra encode` writes.

| # | Paper | Why here | In umbra |
|---|---|---|---|
| 97 | Georgiev et al., [*Arnold: A Brute-Force Production Path Tracer*](https://doi.org/10.1145/3182160), TOG 37(3), 2018 | Unidirectional path tracing, simple and robust: umbra's bet | ADR 0011 |
| 98 | Christensen et al., [*RenderMan: An Advanced Path-Tracing Architecture for Movie Rendering*](https://doi.org/10.1145/3182162), TOG 37(3), 2018 | From REYES to RIS: swappable integrators, BxDFs and LPEs | ADR 0046 |
| 99 | Burley et al., [*The Design and Evolution of Disney's Hyperion Renderer*](https://doi.org/10.1145/3182159), TOG 37(3), 2018 | Rays sorted in huge batches for coherence | ADR 0011, 0071 |
| 100 | Kulla et al., [*Sony Pictures Imageworks Arnold*](https://doi.org/10.1145/3180495), TOG 37(3), 2018 | OSL, many lights and volumes in production | Roadmap 0.9.0, 0.10.0 |
| 101 | Miller, Nezamabadi and Daly, [*Perceptual Signal Coding for More Efficient Usage of Bit Codes*](https://doi.org/10.5594/M001446), SMPTE Annual Technical Conference 2012 | The PQ curve of HDR10, SMPTE ST 2084 | ADR 0028, `movie` |
| 102 | Han et al., [*A Technical Overview of AV1*](https://doi.org/10.1109/JPROC.2021.3058584), Proc. IEEE 109(9), 2021 | The movies' codec: blocks, transforms, film grain | ADR 0028, `movie` |

Verified on 2026-12-21.
