# Production renderers against umbra

A survey of the rendering features of three production renderers, Wētā FX
**Manuka**, Pixar **RenderMan** 26/27 (RIS and XPU) and Autodesk **Arnold**
7.x, and of the research renderer **pbrt-v4** where it has features they
do not, each classified against umbra as of 2026-12-04 (`develop` at
`e1fa5f3`; pbrt-v4 as of 2026-12-05). Domain terms are the glossary's: a
render var is what the others call an AOV.

**Sources.** Primary sources only, except where marked *(secondary)*:

- RenderMan: the RenderMan 27 documentation (`rmanwiki-27.pixar.com`,
  where `rmanwiki.pixar.com` now redirects) and its 27.0 to 27.3 release
  notes.
- Arnold: the Arnold User Guide on `help.autodesk.com` (Arnold 7.5.4), with
  its *What's New* and *Arnold GPU Supported Features and Known
  Limitations* pages.
- Manuka: Fascione, Hanika, Leone, Droske, Schwarzhaupt, Davidovič,
  Weidlich and Meng, *Manuka: A batch-shading architecture for spectral
  path tracing in movie production*, ACM TOG 37(3), 2018,
  [doi:10.1145/3182161](https://doi.org/10.1145/3182161), read from the
  author copy on [Hanika's page][M] and cited below by its section. The
  fxguide article of 2014 ([fx]) is secondary, cited only where the paper
  is silent.
- pbrt-v4: Pharr, Jakob and Humphreys, *Physically Based Rendering: From
  Theory to Implementation*, 4th edition, MIT Press, 2023, read online at
  [pbr-book.org/4ed][p-book] and cited by its section; its source code
  ([mmp/pbrt-v4][p-repo]) and its [scene file format][p-fmt]. The 4th
  edition leaves the realistic camera and Metropolis light transport to
  the code, so the 3rd edition's sections on them are cited.

A ✓ means a source says the renderer has the feature, and links to it. A —
means no source consulted says so: it is not a claim that the renderer
lacks it.

**umbra's status** comes from [ROADMAP.md](../../ROADMAP.md), the README's
*Status*, [architecture.md](../architecture.md), the glossary, the ADRs, the
code and the GitHub issues:

- **DONE**: umbra does it today.
- **PARTIAL**: part of it is built. Usually the scene half is synced and
  the integrator (#102) is still missing.
- **ISSUE #n**: an open issue covers it.
- **RULED OUT (ref)**: a decision excludes it.
- **MISSING**: nothing covers it. Section 17 lists the missing features
  that suit umbra, each with the issue opened for it.

## Contents

- [1. Light transport and integrators](#1-light-transport-and-integrators)
- [2. Sampling and noise](#2-sampling-and-noise)
- [3. Spectral rendering and colour](#3-spectral-rendering-and-colour)
- [4. Lights](#4-lights)
- [5. Materials and BSDFs](#5-materials-and-bsdfs)
- [6. Patterns and textures](#6-patterns-and-textures)
- [7. Geometry and displacement](#7-geometry-and-displacement)
- [8. Volumes](#8-volumes)
- [9. Hair](#9-hair)
- [10. Camera](#10-camera)
- [11. Outputs, render vars and compositing](#11-outputs-render-vars-and-compositing)
- [12. Denoising](#12-denoising)
- [13. Performance, memory and devices](#13-performance-memory-and-devices)
- [14. Pipeline, checkpointing and distribution](#14-pipeline-checkpointing-and-distribution)
- [15. Stylised and non-photorealistic rendering](#15-stylised-and-non-photorealistic-rendering)
- [16. Other](#16-other)
- [16b. pbrt-v4 features not covered above](#16b-pbrt-v4-features-not-covered-above)
- [17. Candidates for new issues](#17-candidates-for-new-issues)
  - [17.1 Velocity motion blur from USD velocities (#591)](#171-velocity-motion-blur-from-usd-velocities-591)
  - [17.2 Nested dielectrics by priority (#592)](#172-nested-dielectrics-by-priority-592)
  - [17.3 Opacity cutouts and stochastic presence (#593)](#173-opacity-cutouts-and-stochastic-presence-593)
  - [17.4 Hair BSDF for basis curves (#594)](#174-hair-bsdf-for-basis-curves-594)
  - [17.5 Dispersion (#595)](#175-dispersion-595)
  - [17.6 Spectral camera response curves (#596)](#176-spectral-camera-response-curves-596)
  - [17.7 Lens attributes Hydra already carries: distortion, split diopter, anamorphic aperture (#597)](#177-lens-attributes-hydra-already-carries-distortion-split-diopter-anamorphic-aperture-597)
  - [17.8 Polygonal aperture and the shutter opening curve (#598)](#178-polygonal-aperture-and-the-shutter-opening-curve-598)
  - [17.9 Motion vector render var (#599)](#179-motion-vector-render-var-599)
  - [17.10 Firefly suppression and NaN guards (#600)](#1710-firefly-suppression-and-nan-guards-600)
  - [17.11 Render time limit (#601)](#1711-render-time-limit-601)
  - [17.12 Gaussian splats (#602)](#1712-gaussian-splats-602)
  - [17.13 Extra clipping planes (#603)](#1713-extra-clipping-planes-603)
  - [17.14 Realistic lens system (#612)](#1714-realistic-lens-system-612)
  - [17.15 Measured BSDFs (#613)](#1715-measured-bsdfs-613)
  - [17.16 Measured spectra (#614)](#1716-measured-spectra-614)
  - [17.17 Spectral render var (#615)](#1717-spectral-render-var-615)
  - [17.18 Variance render vars (#616)](#1718-variance-render-vars-616)
  - [Judged MISSING but not sensible for umbra](#judged-missing-but-not-sensible-for-umbra)

## 1. Light transport and integrators

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Unidirectional path tracing with next event estimation and MIS | Traces paths from the camera, samples a light at each vertex and weights light and BSDF samples by multiple importance sampling. | [✓][M] §3.4 | [✓][rm-pt] | [✓][a-gls] | ISSUE #102 (map #100) |
| Bidirectional path tracing | Joins subpaths traced from the camera and from the lights, which finds light that camera paths seldom reach. | [✓][fx] *(secondary)* | [✓][rm-unified] | — | ISSUE #587 |
| Vertex connection and merging, photon mapping | Adds photon density estimation to BDPT, for caustics and specular-diffuse-specular paths. | [✓][M] §3.4 | [✓][rm-vcm] | — | ISSUE #587 |
| Manifold next event estimation | Connects a shading point to a light through refractive interfaces, for caustics seen through glass. | [✓][M] §3.4 | [✓][rm-manifold] | — | ISSUE #583 |
| Path guiding | Learns where indirect light comes from and samples toward it, mixed with BSDF sampling by MIS. | [✓][M] §3.4 (Vorba et al. 2014) | [✓][rm-guiding] | — | ISSUE #28 |
| Many-light sampling | Chooses lights from a hierarchy, in proportion to their estimated contribution, so the cost does not grow with the number of lights. | [✓][M] §3.4 (light hierarchy) | — | [✓][a-gls] (Global Light Sampling) | RULED OUT (for now, #100) |
| Ray depth limits | Caps path length, per lobe type in RenderMan and Arnold. | [✓][M] §4 | [✓][rm-tracedepth] | [✓][a-raydepth] | ISSUE #102 (a maximum depth only) |
| Nested dielectrics | Resolves overlapping refractive volumes, such as liquid in a glass, by a priority per object. | [✓][M] §3.4 (volume priorities) | [✓][rm-nested] | [✓][a-nested] | ISSUE #592 |
| Stochastic opacity and cutouts | Lets rays pass through a surface with a probability from its opacity or presence, as for leaves cut from cards. | [✓][M] §3.4 (transparency for occlusion rays) | [✓][rm-presence] | [✓][a-opacity] | ISSUE #593 |
| Path regularization | Raises lobe roughness along a path, or blurs indirect speculars, trading bias for less caustic noise. | [✓][M] §4 | [✓][rm-unified] (`specularCurvatureFilter`) | [✓][a-adv] (Indirect Specular Blur) | MISSING |
| Sample clamping, firefly rejection | Caps a sample's radiance, or rejects outliers as they are splatted, to remove fireflies at the cost of bias. | [✓][M] §3.3 (density-based outlier rejection) | [✓][rm-unified] (`directClamp`, `indirectClamp`) | [✓][a-clamp] | ISSUE #600 |
| NaN and infinity suppression | Drops samples that are NaN or infinite before they reach the image, and reports them. | — | [✓][rm-unified] (`suppressNaNs`), [✓][rm-sanitizer] | — | ISSUE #600 |
| Per-object caustics control | Turns caustics on or off for one object. | — | [✓][rm-272] | — | RULED OUT (as [ADR 0009][adr9]: an artistic control with no physical counterpart; confirmed by the maintainer) |
| Baking to textures or point clouds | Renders patterns or illumination into textures instead of an image. | — | [✓][rm-bake], [✓][rm-bakeillum] | [✓][a-gpu] (`uv_camera`) | MISSING |

## 2. Sampling and noise

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Low-discrepancy samplers | Places samples on well-stratified sequences, which converge faster than independent random samples. | — | [✓][rm-rixrng] | [✓][a-whatsnew] (dithered progressive samples, 7.3) | DONE (OpenQMC `PmjBnSampler`, #100) |
| Sampling pattern locked across frames | Seeds the sampler by pixel and pass, not by frame, so noise does not crawl like film grain. | — | — | [✓][a-adv] (Lock Sampling Pattern) | MISSING (the frame's number in the run seeds the sampler too, [architecture *Determinism*][arch-det]) |
| Adaptive sampling | Stops sampling a pixel once its estimated error is below a target. | [✓][M] §3.4 (image space sampling) | [✓][rm-sampling] | [✓][a-adaptive] | ISSUE #233 |
| Per-object sampling weight | Scales the adaptive threshold for one object. | — | [✓][rm-27] (relative pixel variance) | — | MISSING (an extension of #233) |
| Progressive rendering | Renders every pixel a sample at a time, so a noisy whole image appears first and refines. | [✓][M] §5 ("progressions") | [✓][rm-sampling] (incremental) | [✓][a-adaptive] | DONE (sample passes, [ADR 0021][adr21]) |
| Render time limit | Stops a batch render after a time budget and writes what it has. | — | — | [✓][a-whatsnew] (`max_render_seconds`, 7.5.4) | RULED OUT ([ADR 0053][adr53]: the scheduler's, by SIGTERM) |
| Pixel filter choice | Picks the reconstruction filter and its width. | [✓][M] §3.4 | [✓][rm-filtering] | [✓][a-samplefilter] | RULED OUT (#98, #107 wontfix; Blackman-Harris by filter importance sampling) |

## 3. Spectral rendering and colour

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Spectral light transport | Carries light as samples per wavelength rather than as RGB, so lights and surfaces interact through their spectra. | [✓][M] §3.2 | — | — | ISSUE #586 (decided in [ADR 0007][adr7], not built) |
| Hero wavelength sampling | Traces several wavelengths per path, one chosen and the others stratified from it, combined by spectral MIS. | [✓][M] §3.2, §3.4 | — | — | ISSUE #586 |
| Spectral camera response | Integrates the film with the measured spectral sensitivities of the plate's camera, not the CIE observer, so CG matches the footage's metamerism. | [✓][M] §3.2 | — | — | ISSUE #596 ([ADR 0007][adr7] fixes the CIE 1931 2° observer today) |
| Dispersion | Varies the index of refraction with wavelength, as in prisms and gems. | [✓][M] §3.2 | [✓][rm-lamadiel] | [✓][a-transmission] (Abbe number) | ISSUE #595 |
| Thin-film interference, iridescence | Colors a surface by interference in a thin coating, as in soap bubbles and oil films. | [✓][M] §3.2 | [✓][rm-thinfilm], [✓][rm-iridescence] | [✓][a-thinfilm] | ISSUE #105 (OpenPBR's thin film) |
| Blackbody emission | Gives an emitter the spectrum of a black body at a temperature. | — | [✓][rm-blackbody] | [✓][a-blackbody] | PARTIAL (`colorTemperature` is synced as a blackbody; lit with #102) |
| OpenColorIO color management | Converts authored colors and textures into a working space through an OCIO config. | — | [✓][rm-color] | [✓][a-color] | DONE ([ADR 0007][adr7]; the EXR `chromaticities` are not yet written) |

## 4. Lights

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Analytic area lights (rect, disk, sphere, cylinder) and distant lights | Emitters of simple shapes, sampled by their solid angle. | [✓][M] §3.4 (lights are emissive geometry) | [✓][rm-rect] | [✓][a-area] | PARTIAL (synced and intersected; lit with #102) |
| Dome light from an environment map | Lights the scene from an HDR image at infinity. | — | [✓][rm-dome] | [✓][a-skydome] | PARTIAL (synced, with its texture formats; lit with #102) |
| Emissive meshes | Turns any mesh into a light source, sampled as an emitter. | [✓][M] §3.4 | [✓][rm-meshlight] | [✓][a-meshlight] | ISSUE #88 |
| Textured and displaced emitters | Varies emission across a mesh light by a texture, and displaces it. | [✓][M] §3.4 | [✓][rm-272] (`textureColor`) | — | ISSUE #88 (textured emission not named) |
| IES photometric profiles | Shapes a light's emission by a measured goniometric profile. | — | [✓][rm-rect] | [✓][a-photometric] | ISSUE #94 (the profile and its TILT are synced) |
| Portal lights | Guides dome-light samples through windows into an interior. | — | [✓][rm-portal] | [✓][a-portal] | ISSUE #95 (synced and tied to their domes) |
| Physical sun and sky | A dome lit by an analytic sky model rather than a texture. | — | [✓][rm-daylight] (Preetham) | [✓][a-physky] | ISSUE #581 |
| Emissive volumes | Fire and explosions that light the scene. | [✓][M] Fig. 6 (volumetric light sources) | [✓][rm-pxrvolume] | [✓][a-stdvol] | ISSUE #93 |
| Gobos and cookies | Project a texture through a slide in front of a light. | [✓][M] §4 | [✓][rm-gobo], [✓][rm-cookie] | [✓][a-gobo] | MISSING |
| Blockers, rods, ramps, decay and barn-door filters | Modify a light's reach or falloff with no physical occluder. | — | [✓][rm-lightfilters] | [✓][a-lightfilters] | RULED OUT ([ADR 0010][adr10]; a cone's angle stays) |
| Light and shadow linking, trace sets | Restrict which objects a light lights, or which objects cast its shadows. | [✓][M] §4 (shadow casters) | [✓][rm-tracesets] | [✓][a-gpu] (light linking) | ISSUE #618, ISSUE #584 ([ADR 0041][adr41]) |
| Per-light diffuse and specular weights | Scale a light's effect on one lobe. | — | [✓][rm-rect] (Diffuse Amount, Specular Amount) | — | RULED OUT ([ADR 0010][adr10]) |
| Light groups | Tag lights so a render var holds the light of one group. | — | [✓][rm-lpe] | [✓][a-lpe] | ISSUE #97 (light-group naming not settled) |
| AOV lights | A "light" that writes a mask render var and lights nothing. | — | [✓][rm-aovlight] | — | MISSING |

## 5. Materials and BSDFs

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Layered physical surface | One surface of stacked lobes (diffuse, specular, coat, sheen, transmission, subsurface), energy-conserving between layers. | [✓][M] §3.4 (layering system) | [✓][rm-surface], [✓][rm-lama] | [✓][a-openpbr], [✓][a-standard] | ISSUE #105 (OpenPBR and standard surface networks are synced) |
| MaterialX networks | Shading networks of standard MaterialX nodes. | — | [✓][rm-matx] | [✓][a-whatsnew] (MaterialX 1.38.10, OpenPBR node) | PARTIAL (synced as neutral networks, [ADR 0008][adr8]; shaded with #105) |
| OSL shaders | Shaders written in Open Shading Language. | — ([fx]: no OSL; RSL shaders, §3.1) | [✓][rm-osl] | [✓][a-osl] | ISSUE #105 |
| Subsurface scattering, random walk | Simulates light scattering under the surface by tracing paths through the interior, for skin and wax. | [✓][M] §3.4 (Dwivedi sampling) | [✓][rm-sss] | [✓][a-sss] | ISSUE #580 |
| Subsurface scattering, diffusion profiles | Approximates subsurface transport by a radial profile, cheaper and less exact. | [✓][M] §3.4 | [✓][rm-sss] | [✓][a-sss] | ISSUE #580 (an open question there) |
| Hair BSDF | Scattering from fibers (R, TT, TRT lobes, near and far field) for hair and fur. | [✓][M] §3.4 | [✓][rm-hair], [✓][rm-chiang] | [✓][a-hair] | ISSUE #594 |
| Hair level of detail | Merges many distant thin hairs into fewer thicker, more transparent ones. | [✓][M] §3.4 | — | — | MISSING |
| Sheen, fuzz | A retro-reflective lobe for cloth and dust. | — | [✓][rm-fuzz] | [✓][a-openpbr] | ISSUE #105 |
| Clear coat | A dielectric layer over the base. | — | [✓][rm-surface] | [✓][a-openpbr] | ISSUE #105 |
| Thin-walled and two-sided surfaces | A surface with no interior, such as paper or a leaf, or a different material per side. | — | — | [✓][a-twosided] | ISSUE #105 (OpenPBR `geometry_thin_walled`) |
| Metallic flakes | Sparkling flake normals for car paint. | — | [✓][rm-flakes] | [✓][a-carpaint] | ISSUE #105 (through user OSL or MaterialX) |
| Bump mapping | Perturbs the shading normal by a height pattern. | — | [✓][rm-bump] | [✓][a-bump] | ISSUE #96 (bump below the dicing rate) |
| Normal maps | Perturbs the shading normal by a tangent-space texture. | — | [✓][rm-normalmap] | [✓][a-normalmap] | ISSUE #582 |
| Matte and holdout materials | A surface that cuts alpha to zero where it is seen. | [✓][M] §4 | [✓][rm-holdouts] | [✓][a-matte] | ISSUE #577 |

## 6. Patterns and textures

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Mipmapped texture cache | Reads tiled, mipmapped textures through a bounded cache, filtered by the ray's footprint. | [✓][M] §3.1 (only projection texturing needs one) | [✓][rm-txmake] | [✓][a-maketx] | ISSUE #105 (OpenImageIO's texture system; no texel is read today) |
| UDIM tiles | Splits a texture into tiles addressed by UV range. | — | [✓][rm-texture] | [✓][a-udim] | ISSUE #105 (OpenImageIO resolves `<UDIM>`) |
| Ptex | Per-face textures that need no UV layout. | [✓][M] §2.3; [✓][fx] | [✓][rm-ptex] | — | ISSUE #61 |
| Procedural pattern library | Noise, ramps, blends, remaps and color corrections. | [✓][M] §3.1 (RSL) | [✓][rm-patterns] | [✓][a-noise] | ISSUE #105 (MaterialX standard nodes) |
| Triplanar and camera projections | Projects textures along axes or from a camera, with no UVs. | [✓][M] §3.1 (projection-based texturing) | [✓][rm-projector] | [✓][a-triplanar], [✓][a-camproj] | ISSUE #105 (MaterialX `triplanarprojection`) |
| Primvar reads | Feed per-vertex or per-object data authored on the geometry into the network. | [✓][M] §3.1 | [✓][rm-primvar] | [✓][a-userdata] | PARTIAL (`displayColor` reaches the fallback; general reads with #105) |
| Ray-traced patterns (curvature, occlusion, dirt, round corners) | Patterns that trace rays from the shading point to measure the local shape. | — | [✓][rm-curvature], [✓][rm-dirt] | [✓][a-curvature], [✓][a-ao], [✓][a-roundcorners] | MISSING |

## 7. Geometry and displacement

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Polygon meshes | Triangles and n-gons, with face-varying primvars. | [✓][M] §3.4 | [✓][rm-polygons] | [✓][a-polymesh] | DONE |
| Subdivision surfaces diced by screen size | Refines a cage to its limit surface, finer where it covers more pixels. | [✓][M] §3.4 (dicing oracles) | [✓][rm-subdiv] | [✓][a-subd] (adaptive metric) | DONE ([ADR 0016][adr16]) |
| USD implicit gprims | Spheres, cubes, cones, cylinders, capsules and planes. | — | — | — | DONE (tessellated by Hydra's implicit scene index) |
| Displacement, scalar and vector | Moves diced vertices along the normal, or by a vector, from a texture or pattern. | [✓][M] §3.4 | [✓][rm-displace] | [✓][a-disp] | ISSUE #96 |
| Watertight displacement | Welds displaced patch edges so filtering differences do not crack the surface. | [✓][M] §3.4 (welding pass) | [✓][rm-xpu] (always watertight in XPU) | — | ISSUE #96 (not named) |
| Autobump | Moves the displacement detail finer than the dicing into the shading normal. | — | — | [✓][a-disp] | ISSUE #96 (its bump below the dicing rate) |
| Curves | Thin strands for hair, fur and grass. | [✓][M] §3.4 | [✓][rm-curves] | [✓][a-curves] | ISSUE #91 |
| Points | Particles as disks or spheres. | [✓][M] §3.4 | [✓][rm-particles] | [✓][a-points] | ISSUE #92 |
| NURBS and Bézier patches | Parametric surfaces. | [✓][M] §3.4 | [✓][rm-nurbs] | — | MISSING |
| Blobby implicit surfaces | Surfaces defined as a level set of summed field primitives (metaballs). | [✓][M] §3.4 | [✓][rm-implicit] | — | MISSING |
| Instancing, nested | Holds geometry once and places it many times, instances of instances included. | [✓][M] §3.4 | [✓][rm-instancing], [✓][rm-27] (nested) | [✓][a-instancer] | DONE (prototypes and instances, [ADR 0012][adr12]) |
| Procedurals | Geometry generated or loaded by a plugin when a ray first reaches its bounds. | [✓][M] §3.4 | [✓][rm-procedural] | [✓][a-procedural] | MISSING |
| Transformation and deformation motion blur | Samples transforms and points over the shutter. | [✓][M] §3.4 (up to 64 segments) | [✓][rm-shutter] | [✓][a-mblur] | DONE (motion samples) |
| Velocity motion blur | Blurs points, meshes and volumes from authored velocities, with no extra time samples. | — | [✓][rm-273] (`velocityPrimVar` on volumes) | [✓][a-volumes] (velocity grids) | ISSUE #591 |
| Skinning | Deforms meshes by a skeleton. | — | — | [✓][a-whatsnew] (UsdSkel on curves and points) | DONE (#133, through UsdSkel's computations) |
| Alembic | Reads `.abc` caches. | — | — | [✓][a-alembic] | ISSUE #536 |
| Particle caches | Reads simulation caches as points. | — | — | [✓][a-points] (OpenVDB points) | ISSUE #415 |
| Gaussian splats | Renders 3D Gaussian splats captured from photographs. | — | — | [✓][a-whatsnew] (7.5.2), [✓][a-splat] | ISSUE #602 |
| Geometry baking | Writes the diced and displaced meshes to disk. | — | — | [✓][a-whatsnew] (7.3.2) | MISSING |

## 8. Volumes

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Heterogeneous OpenVDB volumes | Smoke, clouds and fire from voxel grids, with absorption, scattering and emission. | [✓][M] §3.4 | [✓][rm-pxrvolume] | [✓][a-volumes], [✓][a-stdvol] | ISSUE #93 |
| Volumes inside closed surfaces | A medium bounded by a mesh, such as the interior of glass or skin. | [✓][M] §3.4 | [✓][rm-aggvol] | [✓][a-polyvolume] | ISSUE #93 (not named) |
| Overlapping and aggregate volumes | Many volumes rendered as one medium, their coefficients summed. | [✓][M] §3.4 | [✓][rm-aggvol] | — | ISSUE #93 (not named) |
| Global atmosphere and fog | A medium that fills the scene. | — | [✓][rm-pxrvolume] (constant fog) | [✓][a-atmo], [✓][a-fog] | ISSUE #93 (as a volume prim) |
| Volume mipmaps | Pre-filtered coarser grids for distant or multiply scattered lookups. | — | [✓][rm-273] | [✓][a-whatsnew] (7.4.5) | MISSING (an optimization inside #93) |
| Chromatic media | Extinction that varies with wavelength, as in skin and Rayleigh scattering. | [✓][M] §3.2, §3.4 | — | — | ISSUE #586 with #93 |

## 9. Hair

The strands are curves (ISSUE #91), the scattering a hair BSDF (ISSUE #594,
section 5), and Manuka's hair level of detail is in section 5. Neither
RenderMan's nor Arnold's documentation names anything else that is
specific to hair.

## 10. Camera

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Perspective and orthographic projection | The standard projections. | [✓][M] §3.4 | [✓][rm-cameras] | [✓][a-persp], [✓][a-ortho] | DONE |
| Thin-lens depth of field | Blurs what lies off the focal plane, through a lens of a given f-number. | [✓][fx] *(secondary)* | [✓][rm-dof] | [✓][a-camcommon] | DONE (`camera_rays.h`) |
| Polygonal aperture (bokeh) and anamorphic aperture | Gives out-of-focus highlights the shape of the iris (blades, curvature, rotation), or an oval for anamorphic lenses. | — | [✓][rm-bokeh] | [✓][a-camcommon] | ISSUE #598 (the blades), ISSUE #597 (the anamorphic oval; Hydra carries `dofAspect`) |
| Film back offset | Shifts the film off the lens axis. | [✓][fx] *(secondary)* | — | [✓][a-persp] (lens shift) | DONE (`aperture_offset`) |
| Tilt-shift lens | Tilts the plane of focus away from the film plane. | [✓][fx] *(secondary)* | [✓][rm-tiltshift] | [✓][a-persp] (lens tilt) | ISSUE #590 |
| Lens distortion | Barrel and pincushion distortion of a real lens, to match a plate. | — | [✓][rm-lensdist] | [✓][a-persp] (radial distortion) | ISSUE #597 (Hydra carries `lensDistortion:*`) |
| Split diopter | Two focus distances in one frame, either side of a line. | — | [✓][rm-diopter] | — | ISSUE #597 (Hydra carries `splitDiopter:*`) |
| Chromatic aberration | A lens that focuses each wavelength differently. | — | [✓][rm-chroma] | — | MISSING |
| Vignetting | Darkens the image toward its corners as a real lens does. | — | [✓][rm-vignetting] | [✓][a-camcommon] (filtermap), [✓][a-vignette] | MISSING |
| Shutter opening curve | The shutter takes time to open and close, so motion trails fade. | — | [✓][rm-shutter] | [✓][a-camcommon] (shutter type) | ISSUE #598 |
| Rolling shutter | Exposes the image line by line, as a CMOS sensor does. | — ([fx]: planned) | [✓][rm-camshutter] | [✓][a-camcommon] | ISSUE #589 |
| Panoramic cameras | Latlong, spherical, fisheye and cylindrical projections. | [✓][M] §3.4 (dicing for fisheye and latlong) | [✓][rm-27] (PxrSphereCamera), [✓][rm-panini] | [✓][a-fisheye], [✓][a-spherical], [✓][a-cyl] | ISSUE #575 (Panini not named) |
| Stereo | Left and right eyes from one camera. | [✓][M] §1.1, §3.3, §3.4 | — | [✓][a-vr] | ISSUE #576 |
| Physical exposure | Scales the image by the camera's ISO, shutter time and f-number. | — | — | [✓][a-camcommon] (stop exposure only) | ISSUE #90 (the scale is synced) |
| Extra clipping planes | Cuts the scene by planes beyond near and far, for cutaways. | — | — | [✓][a-clipgeo] (as a shader) | ISSUE #603 (UsdGeomCamera `clippingPlanes`; Hydra `clipPlanes`) |

## 11. Outputs, render vars and compositing

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Several products and render vars, OpenEXR | Writes several images per frame, each with its own quantities. | [✓][M] §4 | [✓][rm-aov] | [✓][a-aovs] | DONE |
| Depth, normal, albedo | First-hit geometric and material quantities. | — | [✓][rm-unified] | [✓][a-aovs] | DONE |
| Position, reference position, UV, IDs | More first-hit quantities, for compositing and relighting. | — | [✓][rm-unified] (`__Pworld`, `__st`) | [✓][a-aovs] (`P`, `Pref`, `ID`) | ISSUE #550, ISSUE #97 (built-in sources) |
| Motion vectors | Screen-space motion of each pixel, for motion blur in compositing. | — | [✓][rm-aov] (`dPdtime`) | [✓][a-aovs], [✓][a-motionvector] | ISSUE #599 |
| Light path expressions | Render vars that hold the light of paths matching a regular expression over their events. | — | [✓][rm-lpe] | [✓][a-lpe] | ISSUE #97 |
| Custom shader render vars | A shader writes any value into a named render var. | — | [✓][rm-mattes] (user lobes) | [✓][a-aovshaders] | MISSING |
| Cryptomatte | Object and material ID mattes with coverage, for compositing. | — | [✓][rm-crypt] | [✓][a-crypt] | ISSUE #574 |
| Deep OpenEXR | Several samples per pixel, each at its depth. | [✓][M] §4 | [✓][rm-deep] | [✓][a-deep] | ISSUE #588 |
| Holdouts | Objects that cut alpha so CG sits behind a plate. | [✓][M] §4 | [✓][rm-holdouts] | [✓][a-matte] | ISSUE #577 |
| Shadow catcher | Only the shadows cast on an object reach the image, for a plate. | — | [✓][rm-shadowdf] | [✓][a-shadowmatte] | ISSUE #579 |
| Render layers | One render split into composited layers by collection. | — | — | — | ISSUE #578 |
| Light mixer | Recombines light-group render vars with new gains after the render. | — | — | [✓][a-mixer] | MISSING |
| Post-processing (tonemap, bloom, white balance, overlays) | Image operations applied to the frame before it is written. | — | [✓][rm-displayfilters] | [✓][a-imagers] | MISSING |
| Render statistics | Per-phase times and memory, as a report a machine can read. | — | [✓][rm-stats] | [✓][a-stats] | DONE (`--stats`, [ADR 0023][adr23]) |

## 12. Denoising

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Machine-learning denoiser with albedo and normal | Removes Monte Carlo noise from a partly converged frame, guided by feature render vars. | — ([M] §3.4: left to post-process tools) | [✓][rm-denoiser] | [✓][a-oidn], [✓][a-optixdn], [✓][a-noice] | DONE (Open Image Denoise, `denoised`) |
| Temporal denoising | Uses neighboring frames so the denoised result does not flicker. | — | [✓][rm-denoiser] | — | MISSING |

## 13. Performance, memory and devices

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Wavefront, batched execution | Processes large batches of rays stage by stage, with queues between stages. | [✓][M] §2.4 (wavefronts of 2 million rays) | [✓][rm-xpuarch] | — | ISSUE #101, #102 |
| Shade before hit | Shades all diced geometry once, before light transport, and stores the BSDF inputs per vertex. | [✓][M] §3.1 | — | — | MISSING |
| GPU rendering on NVIDIA | Renders the final frame on GPUs. | — | [✓][rm-xpu] | [✓][a-gpu] | PARTIAL (placeholder integrator on OptiX; #103) |
| CPU and GPU on the same frame | Splits one frame between CPUs and GPUs. | — | [✓][rm-27] | — | ISSUE #104 (devices already share passes, [ADR 0021][adr21]) |
| Multiple GPUs | Renders on several GPUs at once. | — | [✓][rm-27] | — | PARTIAL (every device takes passes; #104 for the path tracer) |
| Occlusion culling pass | Traces a coarse pass first to skip dicing and shading of hidden geometry. | [✓][M] §5 | — | — | MISSING |

## 14. Pipeline, checkpointing and distribution

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Checkpoint and resume | Writes a run's progress so a stopped render resumes where it was. | — | [✓][rm-checkpoint] | [✓][a-deep] (append mode, by tile) | DONE ([ADR 0026][adr26]) |
| One frame over several machines | Splits one frame's samples across a cluster. | — | — | — | DONE ([ADR 0035][adr35]) |
| USD through Hydra | Renders a USD stage through a Hydra render delegate. | — | [✓][rm-271] (HdPrman) | [✓][a-usd] | DONE ([ADR 0012][adr12]) |
| Scene-graph operators | Edits the scene at render time: overrides, look switches, path rewrites. | — | — | [✓][a-operators] | MISSING |

## 15. Stylised and non-photorealistic rendering

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Toon shading | Flat bands of light and shadow, with stylized highlights and rims. | — | [✓][rm-stylized] | [✓][a-toon] | MISSING |
| Lines and contours | Outlines drawn where depth, normal or ID change. | — | [✓][rm-stylized] | [✓][a-toon] (edges, silhouettes) | MISSING |
| Hatching, painterly brushes, canvas | Image-space strokes and paper textures. | — | [✓][rm-stylized] | — | MISSING |
| Wireframe | Draws the mesh edges. | — | [✓][rm-wireframe] | [✓][a-wireframe] | MISSING |

## 16. Other

| Feature | What it does | Manuka | RenderMan | Arnold | umbra |
|---|---|---|---|---|---|
| Interactive rendering and live edits | Re-renders as the artist edits the scene in a viewport. | [✓][fx] (Gazebo, relighting) *(secondary)* | [✓][rm-interactive] | [✓][a-whatsnew] (IPR, Arnold Viewport) | RULED OUT ([ROADMAP][roadmap]; [ADR 0006][adr6], [ADR 0012][adr12]) |
| Machine-learning inference on the image | Runs an ONNX image-to-image model as a post-process. | — | — | [✓][a-inference] | MISSING |
| macOS, Windows, AMD and Apple GPUs | Other platforms. | — | [✓][rm-install] | [✓][a-whatsnew] (OIDN on Metal and AMD) | RULED OUT ([architecture §2][arch-con]) |

## 16b. pbrt-v4 features not covered above

pbrt-v4 also has features that sections 1 to 16 already classify:
bidirectional path tracing and stochastic progressive photon mapping
([`bdpt`, `sppm`][p-fmt]; #587), a hair BSDF ([`hair`][p-fmt]; 17.4, #594),
camera sensor response curves ([`PixelSensor`][p-imaging]; 17.6, #596) and
portals on its infinite light ([`portal`][p-fmt]; #95). They are not
repeated here.

| Feature | What it does | pbrt-v4 | umbra |
|---|---|---|---|
| Metropolis light transport | Explores path space with Markov chains that mutate the paths carrying the most light: primary sample space MLT (Kelemen et al. 2002) over bidirectional path tracing, multiplexed over its strategies (Hachisuka et al. 2014). | [✓][p-fmt] (`mlt`), [3rd ed. §16.4][p3-mlt] | MISSING |
| Realistic lens system | Traces camera rays through the spherical elements of a lens prescription, sampling its exit pupil (Kolb et al. 1995), so depth of field, vignetting and distortion come from the lens. | [✓][p-fmt] (`realistic`), [3rd ed. §6.4][p3-lens], [`RealisticCamera`][p-cameras] | ISSUE #612 |
| Measured BSDFs | Evaluates and samples tabulated, spectral reflectance data in the parameterization of Dupuy and Jakob (2018). | [✓][p-measured] §9.8 | ISSUE #613 |
| Measured spectra | Names spectra embedded in the renderer: the complex index of refraction (η, k) of metals, the dispersion of catalog glasses, CIE standard illuminants (A, D, F1 to F12) as emission. | [✓][p-fmt] (named spectra), [✓][p-spectra] §4.5 | ISSUE #614 |
| Spectral image output | Writes each pixel's radiance in wavelength bands as OpenEXR channels, beside RGB. | [✓][p-fmt] (`spectral` film), [✓][p-film] (`SpectralFilm`) | ISSUE #615 |
| Per-pixel variance | Writes each pixel's sample variance and relative variance as channels. | [✓][p-film] (`GBufferFilm`: `Variance`, `RelativeVariance`) | ISSUE #616 |
| Point lights | Emit from a single point, a delta distribution with no area. | [✓][p-point] §12.2 | MISSING (a SphereLight's `treatAsPoint` is not read; the sphere renders at its radius) |
| Spotlights | A point light limited to a cone, falling off smoothly between two angles. | [✓][p-point] §12.2 | PARTIAL (a sphere or disk light with a ShapingAPI cone is synced; lit with #102; the soft falloff is RULED OUT by [ADR 0010][adr10]) |
| Crop window and pixel bounds | Renders only a rectangle of the image. | [✓][p-fmt] (`cropwindow`, `pixelbounds`) | DONE (RenderProduct `dataWindowNDC`) |

## 17. Candidates for new issues

The features this survey found missing that suit umbra (batch, physically
based, USD and Hydra, Linux and NVIDIA, CPU and GPU), each with the issue
opened for it.

### 17.1 Velocity motion blur from USD velocities (#591)

**What.** Points, meshes and point instancers that author `velocities` (and
`accelerations`, `angularVelocities`) blur over the shutter from those
values, with no extra time samples. OpenUSD's
`HdsiVelocityMotionResolvingSceneIndex` turns them into time-sampled points
and transforms, but only Storm registers it
(`pxr/imaging/hdSt/velocityMotionResolvingSceneIndexPlugin.cpp`), so it is
missing from umbra's chain (`src/delegate/session.cc`, `ChainSceneIndices`).
Volume velocity grids blur volumes the same way.
**Who has it.** RenderMan ([volumes][rm-273]), Arnold ([volumes][a-volumes]).
**Depends on.** Nothing for meshes and instancers, which already blur from
motion samples. #92 for points, #93 for velocity grids.

### 17.2 Nested dielectrics by priority (#592)

**What.** Where refractive volumes overlap or touch, such as liquid in a
glass or an ice cube in water, a priority per material decides which
interface is real. The integrator keeps a stack of the media a path is
inside. USD has no standard attribute for the priority, so it needs a
`umbra:` one or a MaterialX convention.
**Who has it.** Manuka ([§3.4][M]), RenderMan ([nested][rm-nested]), Arnold ([nested][a-nested]).
**Depends on.** #102, #105 (transmission closures), #93 (interior media).

### 17.3 Opacity cutouts and stochastic presence (#593)

**What.** `UsdPreviewSurface` `opacity` with `opacityThreshold`, and OpenPBR
`geometry_opacity`, let rays pass through a surface: a cutout below the
threshold, and a probability for partial opacity, decided in the any-hit
programs of Embree and OptiX. Leaves and hair cards depend on it.
**Who has it.** Manuka ([§3.4][M]), RenderMan ([presence][rm-presence]), Arnold ([opacity][a-opacity]).
**Depends on.** #102, #105 (opacity read in the any-hit stage).

### 17.4 Hair BSDF for basis curves (#594)

**What.** A fiber scattering model, such as Chiang et al. 2016 (MaterialX
`chiang_bsdf`), for the curves of #91: R, TT and TRT lobes with azimuthal
roughness and absorption from melanin.
**Who has it.** Manuka ([§3.4][M]), RenderMan ([PxrMarschnerHair][rm-hair], [LamaHairChiang][rm-chiang]), Arnold ([standard_hair][a-hair]).
**Depends on.** #91, #105, #586 (absorption spectra).

### 17.5 Dispersion (#595)

**What.** An index of refraction that varies with wavelength, from OpenPBR
`transmission_dispersion_abbe_number` (or the Abbe number of standard
surface), so prisms and gems split light. Spectral transport gives it for
free: each wavelength refracts at its own angle.
**Who has it.** Manuka ([§3.2][M]), RenderMan ([LamaDielectric][rm-lamadiel]), Arnold ([transmission][a-transmission]).
**Depends on.** #586, #105.

### 17.6 Spectral camera response curves (#596)

**What.** The film integrates spectral samples with a camera's measured
sensitivity curves instead of the CIE 1931 observer, so CG matches the
metamerism of the plate's camera. It revises [ADR 0007][adr7].
**Who has it.** Manuka ([§3.2][M]).
**Depends on.** #586.

### 17.7 Lens attributes Hydra already carries: distortion, split diopter, anamorphic aperture (#597)

**What.** Hydra's camera schema holds `lensDistortion:*` (standard k1/k2 and
fisheye), `splitDiopter:*` and `dofAspect` (`pxr/imaging/hd/camera.h`).
umbra reads none of them. Camera rays would distort, take one of two focus
distances, and sample an oval lens.
**Who has it.** RenderMan ([distortion][rm-lensdist], [split diopter][rm-diopter]), Arnold ([radial distortion][a-persp], [aperture aspect][a-camcommon]).
**Depends on.** Nothing (first hit). It overlaps #590.

### 17.8 Polygonal aperture and the shutter opening curve (#598)

**What.** A lens iris of N blades, with curvature and rotation, so
out-of-focus highlights take its shape. Also a shutter that opens and closes
over time, weighting the motion samples by a curve. Neither has a USD
attribute, so both need `umbra:` camera attributes.
**Who has it.** RenderMan ([bokeh][rm-bokeh], [shutter][rm-shutter]), Arnold ([aperture blades, shutter type][a-camcommon]).
**Depends on.** Nothing (first hit). It overlaps #589.

### 17.9 Motion vector render var (#599)

**What.** A render var of each pixel's screen-space motion over the shutter,
from the first hit's motion samples, for compositing motion blur and for
temporal tools.
**Who has it.** RenderMan ([`dPdtime`][rm-aov]), Arnold ([motion vector][a-motionvector]).
**Depends on.** Nothing (first hit). It sits beside #550 and #97.

### 17.10 Firefly suppression and NaN guards (#600)

**What.** An optional clamp on indirect sample radiance, off by default, and
an unconditional guard that drops NaN and infinite samples, counted in the
stats. Manuka instead rejects outliers by density when splatting.
**Who has it.** Manuka ([§3.3][M]), RenderMan ([clamps, `suppressNaNs`][rm-unified]), Arnold ([clamping][a-clamp]).
**Depends on.** #102. #71 reports the counts.

### 17.11 Render time limit (#601)

**Ruled out** by [ADR 0053][adr53]: a scheduler limits a run's time by
SIGTERM, which suspends it, and #601 is closed.

**What.** `umbra render` stops a frame, or a run, after a time budget and
writes what its passes hold. Sample passes ([ADR 0021][adr21]) make every
pass boundary a valid image, so this is a stop condition on the counter,
like a suspend without the checkpoint.
**Who has it.** Arnold ([`max_render_seconds`][a-whatsnew]).
**Depends on.** Nothing. It is related to #233, which stops pixels by error rather than by time.

### 17.12 Gaussian splats (#602)

**What.** Render `UsdVolParticleField3DGaussianSplat` prims, the schema in
umbra's pinned OpenUSD (`pxr/usd/usdVol`), as ray-traced Gaussians lit with
the scene. Captured environments can then sit beside CG.
**Who has it.** Arnold ([7.5.2][a-whatsnew], [shader][a-splat]).
**Depends on.** #102. Custom primitives in Embree and OptiX, like the shaped lights (#125).

### 17.13 Extra clipping planes (#603)

**What.** UsdGeomCamera `clippingPlanes`, which reach Hydra as `clipPlanes`,
cut away what lies behind each plane, for cutaway shots.
**Who has it.** Arnold ([clip_geo][a-clipgeo], as a shader).
**Depends on.** Nothing (camera rays).

### 17.14 Realistic lens system (#612)

**What.** A camera that traces rays through a lens prescription: spherical
elements with their curvature, thickness, index and aperture, and the
stop. Rays are aimed at the exit pupil's bounds and lost where an element
blocks them, so depth of field, the bokeh, vignetting and distortion come
from the lens; an index that varies with wavelength adds chromatic
aberration. USD has no attribute for a prescription, so it needs a
`umbra:` one.
**Who has it.** pbrt-v4 ([`realistic`][p-fmt], [3rd ed. §6.4][p3-lens]).
**Depends on.** Nothing (first hit); #586 for chromatic aberration. It
overlaps 17.7 (#597), 17.8 (#598) and #590.

### 17.15 Measured BSDFs (#613)

**What.** A BSDF interpolated from measured, spectral reflectance tables in
Dupuy and Jakob's parameterization, as the RGL database publishes them,
and importance sampled through it. MaterialX has no node for it.
**Who has it.** pbrt-v4 ([`measured`][p-fmt], [§9.8][p-measured]).
**Depends on.** #102, #105, #586.

### 17.16 Measured spectra (#614)

**What.** Spectra that RGB only approximates: metals' η(λ) and k(λ),
glasses' index by wavelength, and standard or tabulated illuminants for
lights, named by `umbra:` attributes. It amends [ADR 0007][adr7], where
every color is ACEScg RGB and a blackbody is the only named spectrum.
**Who has it.** pbrt-v4 ([named spectra][p-fmt], [§4.5][p-spectra]).
**Depends on.** #586, #102, #105. Glasses feed 17.5 (#595).

### 17.17 Spectral render var (#615)

**What.** A render var of each pixel's radiance in N wavelength bands,
written as OpenEXR channels, for validation against measurements and for
relighting under other observers.
**Who has it.** pbrt-v4 ([`spectral` film][p-fmt], [`SpectralFilm`][p-film]).
**Depends on.** #586, #102.

### 17.18 Variance render vars (#616)

**What.** Render vars of each pixel's variance and relative variance,
which show where an image is still noisy and feed adaptive sampling. A film keeps only the running mean today, so it needs a second
moment, merged between films.
**Who has it.** pbrt-v4 ([`GBufferFilm`][p-film]).
**Depends on.** Nothing. #233 would read it.

Two MISSING features belong in existing issues instead of new ones: the
per-object sampling weight in #233, and volume mipmaps in #93.

### Judged MISSING but not sensible for umbra

- **Path regularization, indirect specular blur**: biases the image on
  purpose. Try #28, #583 and #587 first.
- **Baking to textures**: produces assets, not images, so it is outside a
  renderer of USD shots.
- **Gobos and cookies**: no UsdLux schema; the physical equivalent, a
  textured card with opacity in front of the light, works once 17.3 lands.
- **AOV lights**: a light that lights nothing is a mask tool. Cryptomatte
  (#574) and render layers (#578) cover masks.
- **Hair level of detail**: a Manuka optimization for its shade-before-hit
  memory. Measure #91 first.
- **Ray-traced patterns (curvature, occlusion, dirt, round corners)**:
  rays traced from inside a shader do not fit a wavefront's shading stage
  (#100), and they fake geometry or lighting.
- **NURBS patches and blobby implicit surfaces**: Hydra has no rprim for
  them ([ADR 0006][adr6], [ADR 0012][adr12]).
- **Render-time procedurals and scene-graph operators**: scenes enter only
  through Hydra, where USD payloads and composition do this work.
- **Geometry baking**: a pipeline export, not a render.
- **Vignetting and chromatic aberration as camera effects**: they would be
  better as a real lens system than as two separate parameters, which is
  17.14 (#612).
- **Metropolis light transport**: its Markov chains render the whole image
  at once with correlated, uneven noise, which does not fit sample passes
  ([ADR 0021][adr21]), the wavefront on the GPU (#100), or frames that
  must not flicker. Revisit only if #587 adopts BDPT.
- **Point lights**: an emitter with no area has infinite radiance and
  casts hard shadows no real light does. UsdLux's `treatAsPoint` is a hint
  a renderer may disregard; the SphereLight renders at its radius.
- **Custom shader render vars**: MaterialX and OSL have no standard way to
  write one; LPE labels (#97) cover most uses.
- **Light mixer, post-processing imagers, ML inference**: compositing steps
  on scene-linear EXRs. `umbra encode` already applies the view transform
  ([ADR 0028][adr28]).
- **Temporal denoising**: Open Image Denoise has no temporal mode. Revisit
  only if flicker shows in sequences.
- **Shade before hit and the occlusion culling pass**: they conflict with
  #100's shade-on-hit wavefront with OSL, and need Manuka's micropolygon
  memory model.
- **Toon, lines, hatching, wireframe**: not physically based, against
  umbra's aim ([ADR 0010][adr10]).

[M]: https://jo.dreggn.org/home/2018_manuka.pdf
[fx]: https://www.fxguide.com/featured/manuka-weta-digitals-new-renderer/

[rm-pt]: https://rmanwiki-27.pixar.com/space/REN27/542231984
[rm-unified]: https://rmanwiki-27.pixar.com/space/REN27/542232083
[rm-vcm]: https://rmanwiki-27.pixar.com/space/REN27/542232008
[rm-manifold]: https://rmanwiki-27.pixar.com/space/REN27/542232143
[rm-guiding]: https://rmanwiki-27.pixar.com/space/REN27/542232972
[rm-tracedepth]: https://rmanwiki-27.pixar.com/space/REN27/542233314
[rm-nested]: https://rmanwiki-27.pixar.com/space/REN27/542221623
[rm-presence]: https://rmanwiki-27.pixar.com/space/REN27/542221558
[rm-sanitizer]: https://rmanwiki-27.pixar.com/space/REN27/542235153
[rm-bake]: https://rmanwiki-27.pixar.com/space/REN27/542232768
[rm-bakeillum]: https://rmanwiki-27.pixar.com/space/REN27/542232797
[rm-rixrng]: https://rmanwiki-27.pixar.com/space/REN27/542237260
[rm-sampling]: https://rmanwiki-27.pixar.com/space/REN27/542233011
[rm-filtering]: https://rmanwiki-27.pixar.com/space/REN27/542233098
[rm-27]: https://rmanwiki-27.pixar.com/space/REN27/542238759
[rm-271]: https://rmanwiki-27.pixar.com/space/REN27/697499649
[rm-272]: https://rmanwiki-27.pixar.com/space/REN27/726761480
[rm-273]: https://rmanwiki-27.pixar.com/space/REN27/857702405
[rm-lamadiel]: https://rmanwiki-27.pixar.com/space/REN27/542219603
[rm-thinfilm]: https://rmanwiki-27.pixar.com/space/REN27/542225088
[rm-iridescence]: https://rmanwiki-27.pixar.com/space/REN27/542215885
[rm-blackbody]: https://rmanwiki-27.pixar.com/space/REN27/542222617
[rm-color]: https://rmanwiki-27.pixar.com/space/REN27/542236678
[rm-rect]: https://rmanwiki-27.pixar.com/space/REN27/542225952
[rm-dome]: https://rmanwiki-27.pixar.com/space/REN27/542226975
[rm-meshlight]: https://rmanwiki-27.pixar.com/space/REN27/542227805
[rm-portal]: https://rmanwiki-27.pixar.com/space/REN27/542228147
[rm-daylight]: https://rmanwiki-27.pixar.com/space/REN27/542227181
[rm-pxrvolume]: https://rmanwiki-27.pixar.com/space/REN27/542220781
[rm-gobo]: https://rmanwiki-27.pixar.com/space/REN27/542230807
[rm-cookie]: https://rmanwiki-27.pixar.com/space/REN27/542228829
[rm-lightfilters]: https://rmanwiki-27.pixar.com/space/REN27/542228334
[rm-tracesets]: https://rmanwiki-27.pixar.com/space/REN27/542233849
[rm-lpe]: https://rmanwiki-27.pixar.com/space/REN27/542234535
[rm-aovlight]: https://rmanwiki-27.pixar.com/space/REN27/542228318
[rm-surface]: https://rmanwiki-27.pixar.com/space/REN27/542213836
[rm-lama]: https://rmanwiki-27.pixar.com/space/REN27/542218994
[rm-matx]: https://rmanwiki-27.pixar.com/space/REN27/542220715
[rm-osl]: https://rmanwiki-27.pixar.com/space/REN27/542222454
[rm-sss]: https://rmanwiki-27.pixar.com/space/REN27/542216157
[rm-hair]: https://rmanwiki-27.pixar.com/space/REN27/542221154
[rm-chiang]: https://rmanwiki-27.pixar.com/space/REN27/542219952
[rm-fuzz]: https://rmanwiki-27.pixar.com/space/REN27/542216066
[rm-flakes]: https://rmanwiki-27.pixar.com/space/REN27/542223474
[rm-bump]: https://rmanwiki-27.pixar.com/space/REN27/542222840
[rm-normalmap]: https://rmanwiki-27.pixar.com/space/REN27/542224317
[rm-holdouts]: https://rmanwiki-27.pixar.com/space/REN27/542233206
[rm-txmake]: https://rmanwiki-27.pixar.com/space/REN27/542236544
[rm-texture]: https://rmanwiki-27.pixar.com/space/REN27/542225070
[rm-ptex]: https://rmanwiki-27.pixar.com/space/REN27/542224432
[rm-patterns]: https://rmanwiki-27.pixar.com/space/REN27/542222258
[rm-projector]: https://rmanwiki-27.pixar.com/space/REN27/542224403
[rm-primvar]: https://rmanwiki-27.pixar.com/space/REN27/542224365
[rm-curvature]: https://rmanwiki-27.pixar.com/space/REN27/542223097
[rm-dirt]: https://rmanwiki-27.pixar.com/space/REN27/542223198
[rm-polygons]: https://rmanwiki-27.pixar.com/space/REN27/542212981
[rm-subdiv]: https://rmanwiki-27.pixar.com/space/REN27/542213016
[rm-displace]: https://rmanwiki-27.pixar.com/space/REN27/542221096
[rm-xpu]: https://rmanwiki-27.pixar.com/space/REN27/542236818
[rm-curves]: https://rmanwiki-27.pixar.com/space/REN27/542212854
[rm-particles]: https://rmanwiki-27.pixar.com/space/REN27/542213120
[rm-nurbs]: https://rmanwiki-27.pixar.com/space/REN27/542212954
[rm-implicit]: https://rmanwiki-27.pixar.com/space/REN27/542213207
[rm-instancing]: https://rmanwiki-27.pixar.com/space/REN27/542213293
[rm-procedural]: https://rmanwiki-27.pixar.com/space/REN27/542237417
[rm-shutter]: https://rmanwiki-27.pixar.com/space/REN27/542231276
[rm-aggvol]: https://rmanwiki-27.pixar.com/space/REN27/542213347
[rm-cameras]: https://rmanwiki-27.pixar.com/space/REN27/542231085
[rm-dof]: https://rmanwiki-27.pixar.com/space/REN27/542231237
[rm-bokeh]: https://rmanwiki-27.pixar.com/space/REN27/542231131
[rm-tiltshift]: https://rmanwiki-27.pixar.com/space/REN27/542231583
[rm-lensdist]: https://rmanwiki-27.pixar.com/space/REN27/542231607
[rm-diopter]: https://rmanwiki-27.pixar.com/space/REN27/542231710
[rm-chroma]: https://rmanwiki-27.pixar.com/space/REN27/542231739
[rm-vignetting]: https://rmanwiki-27.pixar.com/space/REN27/542231763
[rm-camshutter]: https://rmanwiki-27.pixar.com/space/REN27/542231817
[rm-panini]: https://rmanwiki-27.pixar.com/space/REN27/542231871
[rm-aov]: https://rmanwiki-27.pixar.com/space/REN27/542234274
[rm-mattes]: https://rmanwiki-27.pixar.com/space/REN27/542234770
[rm-crypt]: https://rmanwiki-27.pixar.com/space/REN27/1160740868
[rm-deep]: https://rmanwiki-27.pixar.com/space/REN27/542234482
[rm-shadowdf]: https://rmanwiki-27.pixar.com/space/REN27/542235227
[rm-displayfilters]: https://rmanwiki-27.pixar.com/space/REN27/542235044
[rm-stats]: https://rmanwiki-27.pixar.com/space/REN27/542233411
[rm-denoiser]: https://rmanwiki-27.pixar.com/space/REN27/542232528
[rm-xpuarch]: https://rmanwiki-27.pixar.com/space/REN27/654573626
[rm-checkpoint]: https://rmanwiki-27.pixar.com/space/REN27/542233167
[rm-stylized]: https://rmanwiki-27.pixar.com/space/REN27/542221690
[rm-wireframe]: https://rmanwiki-27.pixar.com/space/REN27/542225547
[rm-interactive]: https://rmanwiki-27.pixar.com/space/REN27/542233147
[rm-install]: https://rmanwiki-27.pixar.com/space/REN27/542212198

[a-gls]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/arnold_user_guide_ac_render_settings_ac_lights_settings_html.html
[a-raydepth]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/arnold_user_guide_ac_render_settings_ac_ray_depth_html.html
[a-nested]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/ac-openpbr-surface/ac-openpbr-transmission/arnold_user_guide_ac_openpbr_transmission_ac_nested_dielectrics_html.html
[a-opacity]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/ac-openpbr-surface/ac-openpbr-transmission/arnold_user_guide_ac_openpbr_opacity_html.html
[a-adv]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/ac-sampling/arnold_user_guide_ac_render_settings_ac_advanced_settings_html.html
[a-clamp]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/ac-sampling/arnold_user_guide_ac_render_settings_ac_clamping_html.html
[a-gpu]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-rendering/ac-arnold-gpu/arnold_user_guide_ac_arnold_gpu_ac_features_limitations_html.html
[a-whatsnew]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_whats_new_html.html
[a-adaptive]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/ac-sampling/arnold_user_guide_ac_render_settings_ac_adaptive_sampling_html.html
[a-samplefilter]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/ac-sampling/arnold_user_guide_ac_render_settings_ac_sample_filtering_html.html
[a-transmission]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/ac-standard-surface/arnold_user_guide_ac_standard_surface_ac_transmission_html.html
[a-thinfilm]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/ac-openpbr-surface/arnold_user_guide_ac_openpbr_thinfilm_html.html
[a-blackbody]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_user_guide_ac_utility_shaders_ac_utility_blackbody_html.html
[a-color]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_color_management_html.html
[a-area]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_user_guide_ac_lights_ac_area_light_html.html
[a-skydome]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_core_ac_skydome_light_html.html
[a-meshlight]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_user_guide_ac_lights_ac_mesh_lights_html.html
[a-photometric]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_core_ac_photometric_light_html.html
[a-portal]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_core_ac_light_portal_html.html
[a-physky]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-texture-shaders/arnold_core_ac_physical_sky_html.html
[a-stdvol]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-volume-shaders/arnold_core_ac_standard_volume_html.html
[a-gobo]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/ac-light-filters/arnold_user_guide_ac_light_filters_ac_filter_gobo_html.html
[a-lightfilters]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-lights/arnold_user_guide_ac_lights_ac_light_filters_html.html
[a-lpe]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-output-aovs/arnold_user_guide_ac_output_aovs_ac_expression_aovs_html.html
[a-openpbr]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_user_guide_ac_surface_shaders_ac_open_pbr_html.html
[a-standard]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_user_guide_ac_surface_shaders_ac_standard_surface_html.html
[a-osl]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/arnold_user_guide_ac_shading_ac_osl_shaders_html.html
[a-sss]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/ac-standard-surface/arnold_user_guide_ac_standard_surface_ac_standard_subsurface_html.html
[a-hair]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_standard_hair_html.html
[a-twosided]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_two_sided_html.html
[a-carpaint]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_car_paint_html.html
[a-bump]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_user_guide_ac_utility_shaders_ac_utility_bump2d_html.html
[a-normalmap]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_core_ac_normal_map_html.html
[a-matte]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/ac-common-settings/arnold_user_guide_ac_common_settings_ac_object_matte_html.html
[a-maketx]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-textures/arnold_user_guide_ac_textures_ac_textures_maketx_html.html
[a-udim]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-textures/ac-filename-tokens/arnold_user_guide_ac_filename_tokens_ac_token_udim_html.html
[a-noise]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_shading_html.html
[a-triplanar]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-texture-shaders/arnold_user_guide_ac_texture_shaders_ac_texture_triplanar_html.html
[a-camproj]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_core_ac_camera_projection_html.html
[a-userdata]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/ac-common-settings/arnold_user_guide_ac_common_settings_ac_user_data_html.html
[a-curvature]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_user_guide_ac_surface_shaders_ac_surface_curvature_html.html
[a-ao]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_ambient_occlusion_html.html
[a-roundcorners]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_user_guide_ac_utility_shaders_ac_round_corners_html.html
[a-polymesh]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_polygons_html.html
[a-subd]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/ac-polygons/arnold_user_guide_ac_polygons_ac_subdivision_settings_html.html
[a-disp]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/ac-polygons/arnold_user_guide_ac_polygons_ac_displacement_attributes_html.html
[a-curves]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_curves_html.html
[a-points]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_points_html.html
[a-instancer]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_instancer_html.html
[a-procedural]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_arnold_procedural_html.html
[a-mblur]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-render-settings/arnold_user_guide_ac_render_settings_ac_motion_blur_html.html
[a-volumes]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_volumes_html.html
[a-alembic]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_user_guide_ac_shapes_ac_alembic_html.html
[a-splat]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_gaussian_splat_shader_html.html
[a-polyvolume]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shapes/arnold_core_ac_polymesh_volume_attributes_html.html
[a-atmo]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-volume-shaders/arnold_core_ac_atmosphere_volume_html.html
[a-fog]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-volume-shaders/arnold_user_guide_ac_volume_shaders_ac_volume_fog_html.html
[a-persp]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_perspective_camera_html.html
[a-ortho]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_orthographic_camera_html.html
[a-camcommon]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_common_parameters_html.html
[a-vignette]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-post-processing/arnold_user_guide_ac_lens_effects_ac_lens_vignetting_html.html
[a-fisheye]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_fisheye_camera_html.html
[a-spherical]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_spherical_camera_html.html
[a-cyl]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_cylindrical_camera_html.html
[a-vr]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-cameras/arnold_user_guide_ac_cameras_ac_vr_camera_html.html
[a-clipgeo]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-utility-shaders/arnold_core_ac_clip_geo_html.html
[a-aovs]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-output-aovs/arnold_user_guide_ac_output_aovs_ac_aovs_html.html
[a-motionvector]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_surface_shaders_ac_motion_vector_html.html
[a-aovshaders]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/arnold_user_guide_ac_shading_ac_aov_shaders_html.html
[a-crypt]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/arnold_user_guide_ac_shading_ac_cryptomatte_shader_html.html
[a-deep]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-output-aovs/arnold_user_guide_ac_output_aovs_ac_deep_exr_html.html
[a-shadowmatte]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_core_ac_shadow_matte_html.html
[a-mixer]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-post-processing/arnold_core_ac_light_mixer_html.html
[a-imagers]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_post_processing_html.html
[a-stats]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_diagnostics_html.html
[a-oidn]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-denoising/arnold_user_guide_ac_denoising_ac_denoiser_oidn_html.html
[a-optixdn]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-denoising/arnold_user_guide_ac_denoising_ac_denoiser_optix_html.html
[a-noice]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-denoising/arnold_user_guide_ac_denoising_ac_arnold_denoiser_html.html
[a-usd]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-intro-usd/arnold_user_guide_ac_intro_usd_ac_features_limitations_html.html
[a-operators]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/arnold_user_guide_ac_operators_html.html
[a-toon]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_user_guide_ac_surface_shaders_ac_toon_html.html
[a-wireframe]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-shading/ac-surface-shaders/arnold_user_guide_ac_surface_shaders_ac_surface_wireframe_html.html
[a-inference]: https://help.autodesk.com/cloudhelp/ENU/AR-Core/files/ac-post-processing/arnold_core_ac_inference_html.html

[p-book]: https://pbr-book.org/4ed/contents
[p-repo]: https://github.com/mmp/pbrt-v4
[p-fmt]: https://pbrt.org/fileformat-v4
[p3-mlt]: https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/Metropolis_Light_Transport
[p3-lens]: https://pbr-book.org/3ed-2018/Camera_Models/Realistic_Cameras
[p-cameras]: https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/cameras.h
[p-measured]: https://pbr-book.org/4ed/Reflection_Models/Measured_BSDFs.html
[p-spectra]: https://pbr-book.org/4ed/Radiometry,_Spectra,_and_Color/Representing_Spectral_Distributions.html
[p-imaging]: https://pbr-book.org/4ed/Cameras_and_Film/Film_and_Imaging.html
[p-film]: https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/film.cpp
[p-point]: https://pbr-book.org/4ed/Light_Sources/Point_Lights.html

[adr6]: ../adr/0006-scenes-enter-through-hydra.md
[adr7]: ../adr/0007-spectral-rendering-from-acescg.md
[adr8]: ../adr/0008-materials-cross-as-neutral-networks.md
[adr9]: ../adr/0009-lights-light-everything.md
[adr41]: ../adr/0041-lights-link-and-prims-choose-their-rays.md
[adr53]: ../adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md
[adr10]: ../adr/0010-lights-are-physical.md
[adr12]: ../adr/0012-umbra-is-a-hydra-renderer.md
[adr16]: ../adr/0016-subdivision-surfaces-are-diced-in-the-sync.md
[adr21]: ../adr/0021-frames-render-in-sample-passes-from-one-counter.md
[adr23]: ../adr/0023-phases-are-timed-and-reported.md
[adr26]: ../adr/0026-a-run-is-suspended-to-a-checkpoint.md
[adr28]: ../adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md
[adr35]: ../adr/0035-only-the-render-node-renders.md
[roadmap]: ../../ROADMAP.md
[arch-det]: ../architecture.md#determinism
[arch-con]: ../architecture.md#2-constraints
