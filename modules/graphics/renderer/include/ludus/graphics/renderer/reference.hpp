#pragma once

#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/reference_strand.hpp>
#include <ludus/graphics/rhi/ray.h>

namespace ludus::graphics::renderer
{
struct AtmosphereDescription;
/// Caller-owned random address for layered material estimates; no mutable/global RNG.
/// Scope identifies the receiver/path, Event its sample, and Dimension the material
/// event (0..255, typically the scene bounce). Each event reserves 256 local dimensions
/// in separate evaluation, PDF and continuation key domains. Equal inputs replay.
struct ReferenceBsdfRandomContext final
{
    foundation::math::RandomKey Key{};         ///< Explicit root key, copied; no lifetime requirement.
    foundation::math::RandomAddress Address{}; ///< Logical material event; invalid dimensions reject.
};
/// Declared reflection integral of RT1's GGX lobes, recorded in capture metadata. Authored materials keep
/// their scattering model; the profile chooses how a capture integrates it, so one scene compares both.
/// See "Multiple-scattering GGX profile" in docs/architecture/renderer-systems.md.
enum class ReferenceMaterialProfile : ludus::foundation::uint8
{
    /// The default: single-scattering GGX with height-correlated Smith visibility. Energy scattered between
    /// microfacets is lost, so a white rough metal reflects about 0.31 of a white furnace at roughness 1.
    SingleScattering,
    /// Opt-in prototype: isotropic GGX lobes add Christopher Kulla
    /// and Alejandro Conty's reciprocal compensation lobe for scattering between microfacets, from a tabulated
    /// unit-Fresnel directional albedo, and the revised Fresnel multiplier Favg^2 Eavg / (1 - Favg (1 - Eavg)).
    /// Lossless GGX reflection then integrates to unit albedo within the table's accuracy. Directional GGX,
    /// diffuse lobes, project BRDFs, closure programs, coatings and dielectrics keep their original integrals. The lobe
    /// is cosine sampled with the probability of the deficit 1 - E(view) within each GGX proposal; sampling keeps three
    /// fixed dimensions.
    MultipleScatteringGgx,
};
/// Proposal mapping for sampling the unbounded anisotropic visible-normal density of directional GGX lobes.
/// Both mappings sample the same density with identical widths, BSDF evaluation, reflected-direction PDF, MIS weights
/// and fixed random dimensions; below-surface reflections remain null events.
/// Isotropic GGX lobes are unaffected. See issue #3141 and "Typed diffuse and conductor reference materials" in
/// docs/architecture/renderer-systems.md.
enum class ReferenceVisibleNormalProposal : ludus::foundation::uint8
{
    /// The default: projected-disk warp (Heitz, JCGT 7(4), 2018, sections 3-4 and Appendix B,
    /// https://jcgt.org/published/0007/04/01/paper.pdf).
    DiskWarp,
    /// Spherical-cap sampling in the stretched configuration (Dupuy and Benyoub, High-Performance Graphics 2023,
    /// https://arxiv.org/abs/2306.05044).
    SphericalCap,
};
/// Field operator of an optical reference capture's light connections (positive OpticalWavelengthWorld). Finite lights
/// connect over their light-to-receiver length; directional lights and the environment connect from a virtual source
/// plane beyond the scene, as wave-optics-rendering.md declares in "Distant and environment emission".
/// Both operators are scalar and estimate the integral that wave-optics-rendering.md declares for them, in
/// "Trace scene optical connections"; the CPU oracle and GPU compute traversals implement both.
enum class ReferenceOpticalConnection : ludus::foundation::uint8
{
    /// The default: a Gaussian mode propagated through the scene's interaction regions on a 16 x 16 paraxial
    /// angular-spectrum lattice, which diffracts where geometry clips the mode.
    AngularSpectrum,
    /// The Uniform Theory of Diffraction: the ballistic field of the straight connection plus the coherent field
    /// of each scene edge that diffracts it once, from the incident shadow-boundary terms of Kouyoumjian and
    /// Pathak's wedge coefficient. Only edges whose diffraction points lie in the connection's Gaussian envelope
    /// contribute; corner and multiple diffraction are omitted.
    UtdEdgeDiffraction,
    /// Fraunhofer edge diffraction: the ballistic field plus, coherently, the boundary-diffraction waves of each
    /// interaction region's obstacle projected across the connection, integrated edge by edge with Steinberg et
    /// al.'s closed-form Fraunhofer edge waves under the same Gaussian beam as AngularSpectrum. Corners are included;
    /// each edge diffracts once, and only where the source and receiver see its stationary point.
    FraunhoferEdgeDiffraction,
    /// UtdEdgeDiffraction plus, coherently, the fields of two or three edges that diffract in a row along a
    /// connection, each in a later interaction region than the one before (the edge-to-edge cascade of Kouyoumjian and
    /// Pathak's coefficient, with diffraction points that satisfy Keller's law at every edge). A connection whose
    /// candidate edges exceed eight, or lie in more than three successive regions, records OpticalRegionCapacity.
    UtdMultipleEdgeDiffraction,
};
/// Spectrum of an optical reference capture (positive OpticalWavelengthWorld). Both choices estimate the integral that
/// wave-optics-rendering.md declares for them, in "Spectral optical connections"; the CPU oracle and GPU compute
/// traversals implement both.
enum class ReferenceOpticalSpectrum : ludus::foundation::uint8
{
    /// The default: every connection evaluates at OpticalWavelengthWorld, and its scalar power scales the authored RGB
    /// transport.
    Monochromatic,
    /// Spectral rendering over 380-780 nm: each path draws one uniform wavelength. The authored linear RGB emission,
    /// reflection and transmission factors are uplifted to spectra and evaluated at that wavelength, the optical
    /// connections and glass relays evaluate at it, and the camera's CIE 1931 sensor converts the spectral radiance to
    /// linear RGB. OpticalWavelengthWorld is the optical wavelength of 550 nm light: each path's connections use it
    /// scaled by the sampled wavelength over 550 nm, so 5.5e-7 is physical light and a larger value renders the same
    /// colours as the scene shrunk by the ratio.
    Visible,
};
/// Path sampling of an optical reference capture (positive OpticalWavelengthWorld). Both choices estimate the same
/// declared integral, which wave-optics-rendering.md declares in "Bidirectional optical connections"; the CPU oracle
/// and GPU compute traversals implement both.
enum class ReferenceOpticalPathSampling : ludus::foundation::uint8
{
    /// The default: camera subpaths with next-event optical connections at every rough vertex.
    CameraSubpaths,
    /// Camera subpaths plus one-vertex light subpaths: at every rough camera vertex a light ray from a sampled point on
    /// a finite light lands on a rough surface, which connects to the camera vertex by a binary visibility segment.
    /// The light segment keeps its optical connection. Power-heuristic weights combine the light-vertex connection
    /// with next-event estimation at the same vertex.
    Bidirectional,
    /// Camera subpaths plus light subpaths of every admitted length: at every rough camera vertex a light subpath
    /// scatters from rough vertex to rough vertex, through glass between them, until the path's MaxDepth, and each of
    /// its rough vertices connects to the camera vertex by a binary visibility segment. A light subpath from an
    /// emissive triangle may also reach its first rough vertex through glass, as a camera subpath reaches that emitter;
    /// the light segment then keeps its relayed optical connection. Power-heuristic weights combine every connection
    /// with next-event estimation and with emission found through glass. Scalar optical transport only:
    /// ReferenceOpticalPolarization::Polarimetric is rejected as InvalidDescription.
    BidirectionalLightSubpaths,
};
/// Light-point proposal of an optical reference capture's next-event estimation (positive OpticalWavelengthWorld).
/// Both choices estimate the same declared integral; wave-optics-rendering.md declares the wave-aware proposal in
/// "Wave-aware light sampling", and the CPU oracle and GPU compute traversals implement both.
enum class ReferenceOpticalLightSampling : ludus::foundation::uint8
{
    /// The default: the area-uniform point on the selected emitter triangle.
    Classical,
    /// Steinberg and Pharr's rejection sampling of a scattered direction from the interference of an interaction's
    /// terms ("Wave Tracing", Section 5.2.1), applied to the light segment's free-space diffraction: the point on the
    /// selected emitter triangle is drawn by at most LUDUS_WAVE_SAMPLING_TRIALS area-uniform trials, each accepted with
    /// the normalized interfering power of the segment's single-edge UTD terms. The estimate divides by the point's
    /// exact density. Only emitter triangles are sampled this way, and only where no light-vertex connection competes
    /// (the camera vertex before the receiver is not rough, or the path sampling is CameraSubpaths).
    WaveTerms,
};
/// Light representation of an optical reference capture's transport (positive OpticalWavelengthWorld), as
/// polarimetric-wave-tracing.md declares in "Polarimetric wave tracing". The CPU oracle and GPU compute traversals
/// implement both.
enum class ReferenceOpticalPolarization : ludus::foundation::uint8
{
    /// The default: scalar intensity transport, which every earlier optical capture uses.
    Scalar,
    /// Steinberg and Pharr's polarimetric wave tracing ("Wave Tracing", Section 3): each camera path carries its
    /// measurement's Stokes covector, which smooth glass events, smooth conductor mirrors and the single-scattering GGX
    /// lobe scatter through their Fresnel Mueller matrices and every other lobe depolarizes, and which measures each
    /// light's emission.
    /// Free-space connection operators act equally on both polarizations. Unpolarized single-scattering estimates are
    /// those of Scalar; multiple scattering changes physically.
    Polarimetric,
};
/// Boundary condition of the edges that the UTD connection operators diffract (polarimetric-wave-tracing.md,
/// "Conducting edges"). The CPU oracle and GPU compute traversals implement both.
enum class ReferenceOpticalEdgeBoundary : ludus::foundation::uint8
{
    /// The default: every edge is absorbing (Kirchhoff), diffracting both polarizations alike, as every earlier
    /// optical capture does.
    Absorbing,
    /// Edges whose faces are all conductors (Conductor and AnisotropicMetal materials) diffract the field component
    /// along the edge with Kouyoumjian and Pathak's soft (Dirichlet) coefficient and the component across it with their
    /// hard (Neumann) one, each reflection term tapered to zero on its reflection boundary. Other edges stay absorbing.
    /// Scalar captures take the unpolarized power of the resulting Jones matrix; Polarimetric captures apply the matrix
    /// to the Stokes covector.
    Conducting,
};
/// RT1 RGB reflection input. Scattering selects legacy metallic/roughness,
/// Lambertian diffuse, a tangent-frame rough conductor with complex-IOR Fresnel, or an imported anisotropic
/// metal with base-color Schlick Fresnel. Unequal widths use TangentWorld and single scattering.
/// CoatedDiffuse is a rough dielectric layer over Lambertian reflection with
/// absorption and zero medium scattering. CoatedConductor is the same layer over an
/// isotropic rough conductor (metallic paint): Scattering.AlphaU is the coat alpha,
/// AlphaV the conductor alpha, and Eta/K the conductor's index outside the coat, which
/// the layer divides by CoatingEta. Both interfaces are single-scattering GGX under
/// every Profile. Both typed rough models use Scattering alpha directly. Coatings
/// require isotropy, coat alpha >= LUDUS_COATING_MIN_ALPHA, and IOR >= 1. Their
/// internal depth is LUDUS_COATING_MAX_DEPTH; it does not consume scene bounces. Dielectric and ThinDielectric use
/// one real index (equal Eta channels, an Abbe number in K[0] or zero, zero K[1..2]). Solid interfaces with equal
/// widths at or above LUDUS_SMOOTH_INTERFACE_ALPHA use single-scattering GGX. Thin slabs require smooth interfaces.
/// Both use continuation sampling without a competing direct-light proposal. They refract at the index of
/// WavelengthNanometers (content::scene_format::ComputeDielectricIndex), which is n_d for
/// RGB transport. Scattering media and absorption inside dielectrics
/// are absent. Optical captures (positive OpticalWavelengthWorld) treat a Conductor whose AlphaU and AlphaV both lie
/// below LUDUS_SMOOTH_INTERFACE_ALPHA as a delta mirror with its unpolarized Fresnel reflectance
/// (polarimetric-wave-tracing.md, "Smooth conductors"); every other capture keeps its GGX lobe.
struct ReferenceBsdf final
{
    /// Linear RGB reflectance, each channel in [0,1]; conductor evaluation uses Eta/K instead.
    ludus::foundation::math::Vector3 BaseColor{1, 1, 1};
    /// Metallic fraction in [0,1]. For DiffuseConductorMix, the weight and proposal probability of
    /// the rough conductor lobe. The legacy dielectric normal-incidence reflectance is 0.04.
    ludus::foundation::float32 Metallic = 0;
    /// Legacy perceptual roughness in [0.045,1]; typed conductor/coating alpha comes from Scattering.
    ludus::foundation::float32 Roughness = 0.5F;
    /// Typed optical parameters; default preserves the legacy metallic/roughness model.
    content::scene_format::MaterialScattering Scattering{};
    /// Closure program of a Scattering.Model Program material, borrowed for the duration of each
    /// evaluation or sampling call; null otherwise. BaseColor, Metallic and Roughness are its surface
    /// inputs. A Program material without a program accepted by IsMaterialProgramValid is invalid input.
    const content::scene_format::MaterialProgram* ProgramOrNull = nullptr;
    /// Dielectric only: the view direction lies inside the medium, behind the surface's
    /// oriented front side, so refraction uses the inverse relative index. Thin slabs ignore it.
    bool IsViewerInside = false;
    /// Vacuum wavelength in nanometres of a spectral path; zero for RGB transport. A dielectric evaluates its
    /// dispersive index there (RGB transport explicitly uses n_d), and polarimetric wave tracing reads a rough
    /// conductor's measured Scattering.IndexSpectrum there (RGB transport uses the channel means of Eta and K).
    /// Other models ignore it.
    ludus::foundation::float32 WavelengthNanometers = 0;
    /// Declared reflection integral of the GGX lobes; values outside the enumeration are invalid input.
    ReferenceMaterialProfile Profile = ReferenceMaterialProfile::SingleScattering;
    /// Proposal mapping for directional (anisotropic) GGX visible-normal sampling; values outside the enumeration are
    /// invalid input.
    ReferenceVisibleNormalProposal VisibleNormalProposal = ReferenceVisibleNormalProposal::DiskWarp;
    /// World-space surface tangent and handedness for unequal GGX widths. XYZ is projected onto the
    /// shading plane, and W is -1 for mirrored tangents or +1 for ordinary tangents. A zero or
    /// degenerate tangent uses the reference normal-derived basis. Other lobes ignore the tangent.
    foundation::math::Vector4 TangentWorld{};
};
/// BSDF value and directional density in inverse steradians, without the cosine.
struct ReferenceBsdfEvaluation final
{
    /// Nonnegative linear RGB f; zero outside the shading-normal upper hemisphere.
    ludus::foundation::math::Vector3 Value{};
    /// Exact proposal density for legacy/diffuse/conductor; separate layered directional PDF estimate for coatings.
    ludus::foundation::float32 Pdf = 0;
};
/// One continuation proposal. Below-surface GGX proposals are explicit null events;
/// their probability mass is retained instead of retrying/renormalizing the sampler.
/// Dielectric proposals are specular: see IsSpecular.
struct ReferenceBsdfSample final
{
    /// Unit outgoing world direction when Accepted, otherwise zero.
    ludus::foundation::math::Vector3 Direction{};
    /// Evaluation/density when Accepted. A coating may return a proportional internal-path representation; see
    /// HasProportionalPdf.
    ReferenceBsdfEvaluation Evaluation{};
    /// False is an ordinary zero-contribution sample, distinct from invalid input.
    bool Accepted = false;
    /// Complete continuation throughput multiplier, including the outgoing cosine.
    /// Layered samples use their internal-path weight, independently of the MIS density.
    foundation::math::Vector3 Weight{};
    /// Directional density estimate used for external light/BSDF MIS, in inverse steradians.
    foundation::float32 MisPdf = 0;
    /// True when Evaluation is a proportional path representation: its f*cos/pdf
    /// ratio remains valid, but Evaluation.Pdf must not be used for external MIS.
    bool HasProportionalPdf = false;
    /// True for continuation-only transport (including rough glass) or a directional delta. Evaluation
    /// and MisPdf are zero, Weight is the complete throughput multiplier, Direction may lie
    /// below the surface (transmission), and no light sample competes at this vertex, so emission
    /// found along Direction takes full weight instead of a MIS weight.
    bool IsSpecular = false;
};
/// Evaluate the selected reflection profile. Normal, outgoing view and incoming light
/// must be finite unit vectors within 1e-5 squared-length tolerance. Directions
/// point away from the surface. Dielectrics evaluate to zero value and density for
/// every direction pair (their lobes are deltas). Coatings use one stochastic layered estimate and
/// an independently addressed MIS density estimate. Advance random.Address.Event
/// between estimates to converge. Invalid input preserves output; no allocation.
[[nodiscard]] rhi::RasterStatus EvaluateReferenceBsdf(const ReferenceBsdf&,
                                                      ludus::foundation::math::Vector3 normal,
                                                      ludus::foundation::math::Vector3 view,
                                                      ludus::foundation::math::Vector3 light,
                                                      ReferenceBsdfEvaluation&,
                                                      ReferenceBsdfRandomContext random = {}) noexcept;
/// Sample the matching mixture with three independent values in [0,1): X selects
/// the lobe, Y/Z sample it. Diffuse uses cosine sampling; conductors and legacy
/// pure metals use visible-GGX reflection; legacy mixed surfaces mix cosine diffuse
/// and GGX equally. MultipleScatteringGgx cosine samples the fraction 1 - E(view) of each isotropic GGX proposal for
/// its compensation lobe. DiffuseConductorMix uses Metallic as the conductor proposal probability and returns the
/// weighted sum of both lobe densities. ProjectBrdf chooses one authored cosine-power lobe and returns the full mixture
/// density. A closure program chooses one of its lobes in proportion to the mean of its weight and returns the full
/// mixture density. Dielectrics reflect with probability equal to their Fresnel reflectance (a thin slab's includes its
/// interreflections) and otherwise refract, or pass straight through a thin slab; transmitted radiance is scaled by the
/// inverse squared relative index. Coatings sample an internal layered path using the supplied random context; Weight
/// and MisPdf have distinct contracts. Internal depth and roulette termination are ordinary null samples. Failure
/// preserves output. No allocation, retries, global RNG, energy clamp or hidden roughness change.
[[nodiscard]] rhi::RasterStatus SampleReferenceBsdf(const ReferenceBsdf&,
                                                    ludus::foundation::math::Vector3 normal,
                                                    ludus::foundation::math::Vector3 view,
                                                    ludus::foundation::math::Vector3 samples,
                                                    ReferenceBsdfSample&,
                                                    ReferenceBsdfRandomContext random = {}) noexcept;
/// One diffuse and one specular layer that stand in for a whole surface: the parameters a
/// metallic-roughness raster profile shades with. Values are parameters, not responses: raster shading
/// still applies its own Fresnel to the specular reflectance and attenuates the diffuse by (1 - Fresnel).
struct ReferenceSurfaceSlab final
{
    /// Linear RGB diffuse albedo. Channels can exceed 1 when blended lobe weights do.
    foundation::math::Vector3 DiffuseReflectance{};
    /// Linear RGB specular reflectance at normal incidence (F0).
    foundation::math::Vector3 SpecularReflectance{};
    /// Roughness of the specular layer in [0, 1]; 1 when the surface has no specular layer.
    foundation::float32 SpecularRoughness = 1;
};
/// The slab that the legacy metallic-roughness model, and so every raster profile drawing a material's
/// metallic-roughness approximation, shades with: diffuse albedo baseColor * (1 - metallic), specular
/// reflectance lerp(0.04, baseColor, metallic) and the given perceptual roughness. Inputs are not validated.
[[nodiscard]] ReferenceSurfaceSlab ComputeMetallicRoughnessSlab(foundation::math::Vector3 baseColor,
                                                                foundation::float32 metallic,
                                                                foundation::float32 roughness) noexcept;
/// Collapse a closure program, at the surface inputs BaseColor, Metallic and Roughness of bsdf, into one
/// slab by blending its lobes' parameters. Diffuse and Oren-Nayar lobes, and cosine-power lobes whose
/// exponent is zero (exactly Lambertian), add their RGB weight to the diffuse albedo. Conductor lobes add
/// their weight times the conductor's normal-incidence Fresnel reflectance, and other cosine-power lobes
/// add their weight (their normal-view reflectance), to the specular reflectance. The specular roughness
/// averages the specular lobes' roughness operands, each weighted by the mean of its specular
/// contribution; a cosine-power lobe's operand sets its exponent rather than a GGX width, so a blend that
/// includes one is indicative. The program runs on the CPU oracle's interpreter, so the lobe weights
/// equal the ones EvaluateReferenceBsdf uses.
///
/// This summarizes the program; it is not used by transport. It lets a raster approximation be compared
/// with the program it stands in for.
/// Thanks to Sébastien Hillaire and Charles de Rousiers, "Unreal Engine Substrate: Authoring Materials That
/// Matter", Advances in Real-Time Rendering in Games, SIGGRAPH 2023, slides 58-62 and 75: a principled
/// slab lets a material tree collapse by parameter blending (lerping diffuse albedo, F0 and roughness by
/// the mix weight) into the single closure a cheaper path can afford. Ludus applies that rule to the
/// already flat lobe mixture of a closure program.
/// @param bsdf A Program material with a program accepted by IsMaterialProgramValid and surface inputs
///             EvaluateReferenceBsdf admits.
/// @param outSlab Receives the collapsed slab; preserved on failure.
/// @return Ready, or InvalidDescription for any other model or invalid input. No allocation.
[[nodiscard]] rhi::RasterStatus CollapseReferenceProgram(const ReferenceBsdf& bsdf,
                                                         ReferenceSurfaceSlab& outSlab) noexcept;
/// Selected traversal implementation, recorded in capture metadata.
enum class ReferenceTraversal : ludus::foundation::uint8
{
    /// Explicit asynchronous native BLAS/TLAS queries; unsupported devices reject.
    NativeQueries,
    /// Explicit CPU BVH oracle for validation/offline work. Never silently selected
    /// as a hardware fallback; the same retained geometry/material schema is used.
    CpuOracle,
    /// GPU reference: compute kernels traverse the same median BVH and run transport,
    /// shading and compensated accumulation on the device. Requires compute support,
    /// not native ray queries. Committed sums are read back only for copy/export.
    GpuCompute,
};
/// Direct-light next-event estimator, recorded in capture metadata. The modes estimate
/// the same truncated integral with different proposals and variance.
/// See "Light-sampling modes" in docs/architecture/renderer-systems.md.
enum class ReferenceLightSampling : ludus::foundation::uint8
{
    /// Sampler version 1: one power-CDF emitter triangle, one uniform area sample and its
    /// shadow ray. The default and the validation oracle; captures stay bit-identical.
    UniformArea,
    /// Sampler version 2: resampled importance sampling of one emitter triangle from 32
    /// power-CDF candidates with an unshadowed LTC target, then one projected-solid-angle
    /// and one LTC sample of it under clamped optimal MIS, so up to two shadow rays per
    /// vertex. BSDF hits weigh against a surrogate density with an 8-candidate estimate of
    /// the target's total. Requires the renderer's LTC table; GpuCompute kernels without it
    /// are rejected when reference rendering is enabled.
    ResampledProjectedSolidAngle,
    /// Sampler version 3: ResampledProjectedSolidAngle with a cheaper target, Hill and
    /// Heitz's approximate horizon-clipped form factors of the triangle and of its LTC
    /// transform instead of clipped polygon integrals, kept positive wherever the triangle
    /// has area above the horizon. It estimates the same integral with different variance
    /// and cost, and has its own frozen candidate counts. The selected emitter's samples,
    /// densities and MIS weights are those of ResampledProjectedSolidAngle. Same LTC table
    /// requirement and random layout.
    ResampledFormFactor,
    /// Sampler version 4: independently sample one directional light and one remaining
    /// source per eligible surface vertex. A lone directional light is always selected.
    /// Non-directional lights, emissive triangles and environment retain the UniformArea
    /// proposal within the remaining sources. Uses up to two shadow rays per vertex.
    /// CPU oracle and GPU compute only. Estimates the same geometric integral.
    SeparateDirectional,
};
/// Opt-in retained CPU geometry and native query setup; call before creating meshes.
/// Buffers are admitted against explicit budgets, rather than silently truncating
/// geometry, paths or pixels. Default zero budgets intentionally require authoring.
struct ReferenceRenderingOptions final
{
    /// Explicit traversal choice; native is the default request.
    ReferenceTraversal Traversal = ReferenceTraversal::NativeQueries;
    /// Renderer-owned retained mesh/capture CPU bytes, including transient setup work.
    ludus::foundation::usize CpuByteBudget = 0;
    /// Device-wide known ray buffer/AS bytes plus pending build scratch. Ordinary
    /// raster allocations and opaque driver/pipeline allocations are reported separately.
    ludus::foundation::usize RayByteBudget = 0;
    /// At most this many pixels advance in one tile; positive and at most 2048.
    /// Native mode also requires twice this count within RayCapabilities::MaxRays, and a
    /// ResampledProjectedSolidAngle or ResampledFormFactor capture three times it (two
    /// shadow rays per vertex);
    /// a capture whose count exceeds MaxRays is rejected as Unsupported.
    /// GpuCompute ignores this value and splits samples by row instead.
    ludus::foundation::uint32 TilePixels = 0;
    /// GpuCompute only: renderer-owned packed scene, texel, uniform, accumulation and
    /// status buffer bytes across live captures, including a replacement built by
    /// UpdateReferenceCapture, plus the renderer's LTC table (3407872 bytes) and GGX albedo
    /// table (16640 bytes), which every capture shares and which are charged when rendering
    /// is enabled. Excludes RHI registries, transfer rings, pipelines and driver padding. At
    /// least both tables' size for GpuCompute; other traversals ignore it.
    ludus::foundation::usize GpuByteBudget = 0;
    /// True only when GpuCompute receives the renderer_reference_strand trace kernel.
    /// That kernel exclusively admits compact static strand captures.
    bool HasStrandTrace = false;
    /// GpuCompute row bands per sample. Strand captures submit one segment per tile per depth,
    /// including the final escape query. Zero selects the measured row budget. A positive
    /// count overrides it, capped at the image height. One forces a full-image dispatch
    /// for comparisons and can exceed the device timeout on expensive captures.
    ludus::foundation::uint32 GpuBandCount = 0;
};
/// Corners of one ReferenceMediumDescription boundary triangle.
inline constexpr ludus::foundation::usize REFERENCE_MEDIUM_TRIANGLE_CORNERS = 3;
/// Most boundary triangles of one ReferenceMediumDescription. Both implementations test every
/// boundary triangle on every path segment and visibility ray, so cost grows linearly with it.
inline constexpr ludus::foundation::usize MAX_REFERENCE_MEDIUM_TRIANGLES = 4096;
/// Largest admitted magnitude, in world metres, of each coordinate of a ReferenceMediumDescription
/// boundary corner. Applications that generate a boundary check their corners against it before a capture.
inline constexpr ludus::foundation::float32 MAX_REFERENCE_MEDIUM_COORDINATE_WORLD = 1000000;
/// Largest admitted scattering coefficient, per world metre, of each channel of
/// ReferenceMediumDescription::ScatteringPerWorld.
inline constexpr ludus::foundation::float32 MAX_REFERENCE_MEDIUM_SCATTERING_PER_WORLD = 10000;
/// The phase function of a ReferenceMediumDescription's single-scattering events.
enum class ReferenceMediumPhase : ludus::foundation::uint8
{
    /// The isotropic phase function 1 / (4 pi). Polarimetric optical captures depolarize at its events.
    Isotropic,
    /// Rayleigh scattering by small, optically isotropic spheres: (3 / (16 pi)) (1 + cos^2 theta) for the scattering
    /// angle theta. Polarimetric optical captures apply its Mueller matrix in the scattering plane's frames, so
    /// unpolarized light scattered at 90 degrees leaves polarized across that plane.
    Rayleigh,
};
/// One bounded homogeneous absorbing and single-scattering medium for CpuOracle and GpuCompute reference captures.
///
/// The boundary is an invisible, index-matched interface (pbrt-v4's `interface` material): it
/// neither scatters nor occludes, and it is not part of the snapshot, so raster, GPU preview and
/// render-graph passes never see it. It must be a closed, consistently oriented triangle mesh whose
/// oriented front side (counterclockwise corners, right-hand normal) faces the outside: every
/// directed edge appears exactly once and its reverse exactly once, with bit-identical corners.
/// Several disjoint closed pieces form one medium; overlapping or nested media are unsupported.
///
/// Both tracers follow every camera, continuation and light-visibility segment through the
/// boundary's ordered crossings. A crossing against the outward normal enters the medium, one
/// along it leaves; the camera's initial state is the crossing count along its primary ray, so
/// camera origins inside the medium need no extra input. Each segment is attenuated by the
/// Beer-Lambert transmittance exp(-sigma_t * length inside), per RGB channel, with the extinction
/// sigma_t = AbsorptionPerWorld + ScatteringPerWorld. Light sources and scattering surfaces inside the
/// medium are allowed. A segment whose crossings leave the inside count outside {0, 1}, for example
/// through an open boundary or a ray through an edge that was not resolved, fails its path with
/// ReferenceFailure::InvalidMediumCrossing.
///
/// A positive ScatteringPerWorld adds single scattering: every camera and continuation segment that
/// crosses the medium draws one scattering event, uniformly in distance over the span between its
/// first and last boundary crossing, and estimates the light it scatters toward the path with the
/// phase function of Phase and one next-event light sample per light technique
/// (renderer-systems.md, "Homogeneous single-scattering medium reference"). The event's light
/// visibility includes surface occlusion and the medium's transmittance to the light. Paths never
/// continue from a medium event, so light that scatters more than once in the medium is outside the
/// estimated integral. A zero ScatteringPerWorld draws nothing and leaves an absorbing capture bit for
/// bit.
///
/// Optical captures (ReferenceCaptureDescription::OpticalWavelengthWorld > 0) accept a medium only with
/// the AngularSpectrum connection, the Monochromatic spectrum, CameraSubpaths and Classical light
/// sampling; other optical combinations report Unsupported. Their light connections are attenuated by
/// the medium, and polarimetric captures scatter the measurement through Phase's Mueller matrix
/// (renderer-systems.md, "Polarized medium scattering in optical captures").
///
/// Thanks to Julian Fong, Magnus Wrenninge, Christopher Kulla and Ralf Habel, "Production
/// Volume Rendering", SIGGRAPH 2017 course, sections 2.3.1, 3.2 and 3.4,
/// https://doi.org/10.1145/3084873.3084907, for closed-form homogeneous transmittance and
/// transmittance accumulated over ordered boundary crossings.
struct ReferenceMediumDescription final
{
    /// Borrowed world-space corners, REFERENCE_MEDIUM_TRIANGLE_CORNERS per triangle for
    /// 1..MAX_REFERENCE_MEDIUM_TRIANGLES triangles, copied during Begin/Update. Each corner is finite and within
    /// +/-MAX_REFERENCE_MEDIUM_COORDINATE_WORLD metres; every triangle has positive area.
    ludus::foundation::BorrowedView<const ludus::foundation::math::Vector3> BoundaryCornersWorld;
    /// Linear RGB absorption coefficient sigma_a of the enclosed medium, per world metre. Each channel
    /// is finite and in [0, content::scene_format::MAX_MEDIUM_ABSORPTION_PER_WORLD]; zero is vacuum.
    ludus::foundation::math::Vector3 AbsorptionPerWorld{};
    /// Linear RGB scattering coefficient sigma_s of the enclosed medium, per world metre. Each channel is
    /// finite and in [0, MAX_REFERENCE_MEDIUM_SCATTERING_PER_WORLD]; zero is a purely absorbing medium.
    ludus::foundation::math::Vector3 ScatteringPerWorld{};
    /// Phase function of the scattering events; ignored while ScatteringPerWorld is zero. A value outside
    /// ReferenceMediumPhase rejects the capture with InvalidDescription.
    ReferenceMediumPhase Phase = ReferenceMediumPhase::Isotropic;
};
/// A fixed world-space sensor ray for measuring directional scene radiance with RT1.
struct ReferenceProbeRay final
{
    /// Origin in world metres, within the reference world-coordinate range.
    foundation::math::Vector3 OriginWorld{};
    /// Unit direction from the sensor into the scene.
    foundation::math::Vector3 DirectionWorld{0, 0, 1};
    /// Test two frozen sensor inputs for equality when deciding whether accumulation can continue.
    [[nodiscard]] friend constexpr bool operator==(const ReferenceProbeRay&, const ReferenceProbeRay&) = default;
};
/// Fewest blades of a polygonal ReferenceThinLens aperture.
inline constexpr ludus::foundation::uint32 MIN_REFERENCE_APERTURE_BLADES = 3;
/// Most blades of a polygonal ReferenceThinLens aperture.
inline constexpr ludus::foundation::uint32 MAX_REFERENCE_APERTURE_BLADES = 32;
/// Ideal thin lens of a perspective reference camera. Every camera ray starts at a uniformly sampled point of the
/// aperture and passes through the point where its pinhole ray meets the plane of focus, so a committed pixel is the
/// mean radiance over its footprint and the aperture. The lens has no vignetting, distortion, diffraction or exposure:
/// opening the aperture changes defocus alone. GameplayCamera's CameraOptics supplies matching fields.
///
/// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering", 4th edition, section 5.2.3,
/// "The Thin Lens Model and Depth of Field", https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models, for
/// the aperture and focus-plane construction.
struct ReferenceThinLens final
{
    /// Diameter of the circle through the blade vertices, or of the circular aperture, in world units: finite and
    /// nonnegative. Zero, the default, is the pinhole camera, whose rays, random dimensions and output are unchanged;
    /// the other members are then ignored.
    ludus::foundation::float32 ApertureDiameterWorld = 0;
    /// True focuses at infinity: every aperture point keeps its pinhole ray's direction.
    bool IsFocusedAtInfinity = true;
    /// Distance from the camera position to the plane of focus along the view axis, in world units: finite and
    /// positive. Ignored while IsFocusedAtInfinity is true.
    ludus::foundation::float32 FocusDistanceWorld = 1;
    /// Zero for a circular aperture, otherwise the edge count of a regular polygon, in
    /// MIN_REFERENCE_APERTURE_BLADES..MAX_REFERENCE_APERTURE_BLADES.
    ludus::foundation::uint32 BladeCount = 0;
    /// Finite rotation of the first blade vertex from the image's right towards its top, in radians. A circular
    /// aperture ignores it.
    ludus::foundation::float32 BladeRotationRadians = 0;
    /// Test two frozen lenses for equality when deciding whether accumulation can continue.
    [[nodiscard]] friend constexpr bool operator==(const ReferenceThinLens&, const ReferenceThinLens&) = default;
};
/// Immutable reference integral and stop target. Camera coordinates and matrices
/// match raster canonical XY [-1,1], depth [0,1], Y up, top-left image rows.
struct ReferenceCaptureDescription final
{
    /// Exact unjittered raster world-to-clip matrix, finite and invertible.
    ludus::foundation::math::Matrix4 WorldToClip = ludus::foundation::math::Matrix4::Identity();
    /// Perspective pinhole position in world meters; ignored for orthographic origins.
    ludus::foundation::math::Vector3 CameraPosition{0, 0, 1};
    /// Orthographic rays start on the unprojected near plane; perspective starts at the pinhole.
    bool OrthographicCamera = false;
    /// False uses near depth zero/far one; true uses reverse-Z near one/far zero.
    /// Primary clipping follows this raster convention; secondary ranges are independent.
    bool ReverseZ = false;
    /// Infinite reverse-Z perspective far plane; secondary distance still stays bounded.
    bool InfiniteFar = false;
    /// Physical capture width; positive and admitted within the CPU budget.
    ludus::foundation::uint32 Width = 0;
    /// Physical capture height; positive and admitted within the CPU budget.
    ludus::foundation::uint32 Height = 0;
    /// Minimum committed samples per pixel requested before completion, 1..16777215.
    /// Increasing only this value continues the same accumulation.
    ludus::foundation::uint32 TargetSamples = 1;
    /// Maximum scattering events, 1..64. Emission/environment after the last event
    /// is evaluated. This explicitly truncates transport and introduces depth bias.
    ludus::foundation::uint32 MaxDepth = 4;
    /// Begin compensated Russian roulette after this many scattering events, 1..64.
    ludus::foundation::uint32 RouletteDepth = 3;
    /// Finite positive secondary-ray range in meters, at most 2000000.
    ludus::foundation::float32 SecondaryDistance = 1000000;
    /// Constant linear environment radiance in [0,10000], independently sampled
    /// with uniform sphere density. No baked lighting, AO or prefiltered IBL is added.
    ludus::foundation::math::Vector3 Environment{};
    /// Spatial coherence width in metres of the environment's field across each of its directions, in
    /// [0,MAX_DISTANT_COHERENCE_WIDTH_METERS], as DirectLight::CoherenceWidthMeters declares it for a directional
    /// light. Only a positive OpticalWavelengthWorld reads it; zero keeps each direction one coherent beam. With a
    /// positive wavelength, a positive width below OpticalWavelengthWorld, here or on a light, is rejected as
    /// InvalidDescription, because the paraxial model would spread directions by more than 1 / (2 pi) radians.
    /// Recorded in the integral key: changing it replaces the job and resets accumulation.
    ludus::foundation::float32 EnvironmentCoherenceWidthMeters = 0;
    /// Optional ready HDR map, retained at Begin/Update; replaces Environment.
    /// Reference transport samples raw source radiance and its solid-angle CDF,
    /// never raster prefiltered mips or diffuse SH. Same device is required.
    const EnvironmentMap* EnvironmentTextureOrNull = nullptr;
    /// Borrowed analytic directional/point/spot lights, validated and copied during
    /// Begin/Update. Existing L4 range/spot windows are part of this declared profile.
    const DirectLight* Lights = nullptr;
    /// At most 128 unique lights; no L4 eight-light selection or overflow dropping.
    ludus::foundation::usize LightCount = 0;
    /// Fixed integer texture mip for both CPU shading and native opacity acceptance.
    /// Overrides per-material LOD selection, mip interpolation and LOD clamps.
    /// Every sampled color/surface/emission texture must retain this CPU mip.
    /// NativeQueries rejects authored masked materials until native opacity can
    /// evaluate routed UVs and vertex alpha; CpuOracle/GPU preview support them.
    ludus::foundation::uint32 TextureMip = 0;
    /// Reproducible Philox capture seed; sampling is addressed by pixel/sample/dimension.
    ludus::foundation::uint64 Seed = 0;
    /// Disable pixel jitter for primary-ray AOV/raster parity experiments. Recorded
    /// in the integral key; this estimates center rays rather than pixel footprints.
    bool CenterRays = false;
    /// Thin lens of a perspective camera, evaluated by every traversal; the default is a pinhole. Recorded in the
    /// integral key: changing it replaces the job and resets accumulation. CenterRays still samples the aperture. A
    /// positive aperture with OrthographicCamera or ProbeRays, and members outside their documented ranges, are
    /// rejected as InvalidDescription.
    ReferenceThinLens Lens{};
    /// Direct-light next-event estimator. Recorded in the integral key: changing it
    /// replaces the job and resets accumulation. Values outside the enumeration are rejected.
    /// A snapshot with a positive-distance Skin material, whose subsurface transport CpuOracle and
    /// GpuCompute evaluate, admits only UniformArea and SeparateDirectional; the resampled estimators
    /// report Unsupported (renderer-systems.md, "Reference skin subsurface scattering").
    ReferenceLightSampling LightSampling = ReferenceLightSampling::UniformArea;
    /// Reflection integral of GGX lobes, applied by every traversal. Recorded in the integral key: changing it replaces
    /// the job and resets accumulation. Values outside the enumeration are rejected.
    ReferenceMaterialProfile MaterialProfile = ReferenceMaterialProfile::SingleScattering;
    /// Proposal mapping for directional (anisotropic) GGX visible-normal sampling, applied by CpuOracle and
    /// GpuCompute. Recorded in the integral key: changing it replaces the job and resets accumulation. Values outside
    /// the enumeration are rejected.
    ReferenceVisibleNormalProposal VisibleNormalProposal = ReferenceVisibleNormalProposal::DiskWarp;
    /// Field operator of the optical connections that a positive OpticalWavelengthWorld, declared next, enables.
    /// Recorded in the integral key: changing it replaces the job and resets accumulation. UtdEdgeDiffraction,
    /// FraunhoferEdgeDiffraction or UtdMultipleEdgeDiffraction with a zero wavelength, and values outside the
    /// enumeration, are rejected as InvalidDescription.
    ReferenceOpticalConnection OpticalConnection = ReferenceOpticalConnection::AngularSpectrum;
    /// Spectrum of the optical connections that a positive OpticalWavelengthWorld enables. Recorded in the integral
    /// key: changing it replaces the job and resets accumulation. Visible with a zero wavelength, and values outside
    /// the enumeration, are rejected as InvalidDescription.
    ReferenceOpticalSpectrum OpticalSpectrum = ReferenceOpticalSpectrum::Monochromatic;
    /// Path sampling of the optical transport that a positive OpticalWavelengthWorld enables. The declared integral
    /// does not depend on it, but it is recorded in the integral key: changing it replaces the job and resets
    /// accumulation. Bidirectional or BidirectionalLightSubpaths with a zero wavelength, BidirectionalLightSubpaths
    /// with ReferenceOpticalPolarization::Polarimetric, and values outside the enumeration, are rejected as
    /// InvalidDescription.
    ReferenceOpticalPathSampling OpticalPathSampling = ReferenceOpticalPathSampling::CameraSubpaths;
    /// Next-event light-point proposal of the optical transport that a positive OpticalWavelengthWorld enables. The
    /// declared integral does not depend on it, but it is recorded in the integral key: changing it replaces the job
    /// and resets accumulation. WaveTerms with a zero wavelength, and values outside the enumeration, are rejected as
    /// InvalidDescription.
    ReferenceOpticalLightSampling OpticalLightSampling = ReferenceOpticalLightSampling::Classical;
    /// Light representation of the optical transport that a positive OpticalWavelengthWorld enables. Recorded in the
    /// integral key: changing it replaces the job and resets accumulation. Polarimetric with a zero wavelength, and
    /// values outside the enumeration, are rejected as InvalidDescription.
    ReferenceOpticalPolarization OpticalPolarization = ReferenceOpticalPolarization::Scalar;
    /// Polarimetric only: an ideal analyzer in front of the camera, whose axis is OpticalAnalyzerAxisWorld projected
    /// across each camera ray: a linear analyzer, or with a nonzero OpticalAnalyzerEllipticity an elliptical or
    /// circular one. It halves unpolarized light. Recorded in the integral key. True with Scalar polarization is
    /// rejected as InvalidDescription.
    bool HasOpticalAnalyzer = false;
    /// Polarimetric only: an ideal polarizer in front of every light (emitters, analytic and directional lights and
    /// the environment), whose axis is OpticalLightPolarizerAxisWorld projected across the emitted direction: a linear
    /// polarizer, or with a nonzero OpticalLightPolarizerEllipticity an elliptical or circular one. Light emitted along
    /// the axis is blocked. It halves the emitted power. Recorded in the integral key. True with Scalar polarization is
    /// rejected as InvalidDescription.
    bool HasOpticalLightPolarizer = false;
    /// Boundary condition of the edges that the UTD operators diffract. Recorded in the integral key: changing it
    /// replaces the job and resets accumulation. Conducting requires a positive OpticalWavelengthWorld,
    /// UtdEdgeDiffraction or UtdMultipleEdgeDiffraction, and an OpticalPathSampling other than
    /// BidirectionalLightSubpaths; otherwise, and for values outside the enumeration, the
    /// description is rejected as InvalidDescription. Absorbing captures are unchanged bit for bit.
    ReferenceOpticalEdgeBoundary OpticalEdgeBoundary = ReferenceOpticalEdgeBoundary::Absorbing;
    /// Polarimetric only: a uniform uniaxial birefringent plate in front of the camera, between the scene and the
    /// analyzer, that every camera ray crosses at its own incidence. It is an ideal linear retarder whose
    /// eigenpolarizations are the ordinary and extraordinary waves' and whose retardance at a path's optical wavelength
    /// is that of their order-0 paths (Steinberg, EGSR 2019, Eqs. (2) and (24)); its faces transmit fully and reflect
    /// nothing, and the indices do not disperse (polarimetric-wave-tracing.md, "Birefringent plate"). Recorded in the
    /// integral key. True with Scalar polarization, a nonfinite or zero normal or axis, an index below one or a
    /// negative or nonfinite thickness is rejected as InvalidDescription.
    bool HasOpticalPlate = false;
    /// The ellipticity angle chi, in radians within [-pi/4, pi/4], of the state that the camera analyzer transmits:
    /// the analyzer is a quarter-wave retarder whose fast axis is the projected OpticalAnalyzerAxisWorld, followed by a
    /// linear polarizer turned by chi from it toward cross(propagation, axis), where the propagation points into the
    /// camera. Zero is the linear analyzer, pi/4 a right-circular and -pi/4 a left-circular analyzer. Positive angles
    /// are right-handed: the field turns clockwise as seen looking toward the source (polarimetric-wave-tracing.md,
    /// "Circular and elliptical polarization"). Used only with HasOpticalAnalyzer; recorded in the integral key.
    /// Nonfinite values and values outside the range are rejected as InvalidDescription.
    ludus::foundation::float32 OpticalAnalyzerEllipticity = 0;
    /// The ellipticity angle chi, in radians within [-pi/4, pi/4], of the fully polarized state that leaves every
    /// light's polarizer: Stokes (1, cos 2chi, 0, sin 2chi) / 2 of the emitted power in the frame whose x is the
    /// projected OpticalLightPolarizerAxisWorld and whose z is the emitted direction. Zero is linear, pi/4
    /// right-circular and -pi/4 left-circular light, with the handedness of OpticalAnalyzerEllipticity. Used only with
    /// HasOpticalLightPolarizer; recorded in the integral key. Nonfinite values and values outside the range are
    /// rejected as InvalidDescription.
    ludus::foundation::float32 OpticalLightPolarizerEllipticity = 0;
    /// The analyzer's world axis when HasOpticalAnalyzer; finite and nonzero, otherwise InvalidDescription. Need not
    /// be unit length.
    ludus::foundation::math::Vector3 OpticalAnalyzerAxisWorld{1, 0, 0};
    /// The light polarizer's world axis when HasOpticalLightPolarizer; finite and nonzero, otherwise
    /// InvalidDescription. Need not be unit length.
    ludus::foundation::math::Vector3 OpticalLightPolarizerAxisWorld{1, 0, 0};
    /// The plate's normal when HasOpticalPlate; finite and nonzero, either side. Need not be unit length.
    ludus::foundation::math::Vector3 OpticalPlateNormalWorld{0, 0, 1};
    /// The plate's optic axis when HasOpticalPlate; finite and nonzero, either sense. Need not be unit length.
    ludus::foundation::math::Vector3 OpticalPlateAxisWorld{1, 0, 0};
    /// The plate's ordinary refractive index when HasOpticalPlate; at least one. An extraordinary index equal to it
    /// makes an isotropic plate that leaves every measurement unchanged.
    foundation::float32 OpticalPlateOrdinaryIndex = 1;
    /// The plate's extraordinary refractive index when HasOpticalPlate, for light polarized along the optic axis; at
    /// least one. Above the ordinary index the plate is positively birefringent (quartz), below it negatively
    /// (calcite).
    foundation::float32 OpticalPlateExtraordinaryIndex = 1;
    /// The plate's thickness in world metres when HasOpticalPlate, on the scale of OpticalWavelengthWorld: the
    /// retardance depends on its ratio to each path's optical wavelength.
    foundation::float32 OpticalPlateThicknessWorld = 0;
    /// Zero retains geometric reference transport. Positive metres enable scalar paraxial Gaussian-mode
    /// coupling on light connections, including coherent diffraction by successive scene regions. Directional lights
    /// and the environment connect as one spatially coherent beam per direction from a plane beyond the scene's
    /// bounding sphere, with its waist at the receiver; the UTD operator takes that source's plane wave. A declared
    /// coherence width (DirectLight::CoherenceWidthMeters, EnvironmentCoherenceWidthMeters) tilts each connection's
    /// direction by one draw of its Gaussian Schell-model ensemble of plane waves.
    /// The positive range starts at one nanometre; smaller values reject before capture preparation.
    /// Rough surface scattering stays classical, in RGB or, with OpticalSpectrum Visible, in uplifted spectra at each
    /// path's wavelength, and unpolarized unless OpticalPolarization is Polarimetric. Uses next-event estimation alone
    /// for light endpoints reached from rough vertices: continuation emission/environment after them is omitted,
    /// avoiding double counting with optical visibility. Emission reached through glass (smooth dielectric reflection
    /// and transmission, which no light sample reaches) or by a smooth conductor's mirror reflection (a Conductor whose
    /// widths lie below LUDUS_SMOOTH_INTERFACE_ALPHA) keeps full weight; its connection, or the environment's distant
    /// connection, is relayed coherently back through these events to the last rough vertex or the camera. Requires
    /// UniformArea and CpuOracle/GpuCompute; NativeQueries rejects this profile, and GpuCompute reports Unsupported
    /// unless EnableReferenceRendering received the `renderer_reference_optical` kernel. Lattice, projection and range
    /// limits are documented in wave-optics-rendering.md, "Wave tracing". Changing wavelength resets accumulation.
    /// Nonfinite/negative values are rejected. No silent fallback.
    foundation::float32 OpticalWavelengthWorld = 0;
    /// Optional borrowed bounded absorbing medium, validated and copied during Begin/Update; null is
    /// vacuum and keeps every existing capture bit for bit. The medium joins the integral key:
    /// changing its corners, coefficients or phase replaces the job. CpuOracle and GpuCompute only:
    /// NativeQueries, GPU preview and the optical combinations that ReferenceMediumDescription excludes
    /// report Unsupported, so an application selects one of the two supported traversals explicitly. Invalid boundaries
    /// and coefficients report InvalidDescription. A snapshot with a positive-distance Skin material reports
    /// Unsupported with a medium, a positive OpticalWavelengthWorld or NativeQueries.
    const ReferenceMediumDescription* MediumOrNull = nullptr;
    /// Optional World atmosphere for camera rays that miss geometry. Begin/Update resolve and copy
    /// its celestial boundary at CameraPosition when the observer is inside the atmosphere shell.
    /// Solar and lunar disks, stars and planets contribute scene-linear background radiance after
    /// extinction and ground occlusion. Environment and Lights still supply surface lighting.
    /// When ShouldLightScene is true, supply the resolved atmosphere as EnvironmentTextureOrNull.
    /// Camera misses then reconstruct its RGB radiance with bilinear filtering.
    /// Null or disabled leaves the ordinary background. Invalid active fields reject the capture.
    const AtmosphereDescription* AtmosphereBackgroundOrNull = nullptr;
    /// Optional row-major sensor primary rays, exactly Width * Height when present, copied on Begin/Update.
    /// The ray at each output index is reused for every sample. Its interval starts at zero and ends at
    /// SecondaryDistance. The scene, BSDF, light sampling and continuation integrals use the normal RT1 pipeline.
    /// CpuOracle and GpuCompute support this mode. Pixel readback returns radiance; LUHDR camera export is unsupported.
    foundation::BorrowedView<const ReferenceProbeRay> ProbeRays = {nullptr, 0};
    /// Optional environment-only capture of static strands with an otherwise empty
    /// scene. CpuOracle and the explicit GpuCompute strand kernel are supported.
    /// Closed caps absorb and transport uses fiber-only continuation sampling.
    /// Analytic lights, medium, optical connections and active roulette are unsupported.
    const ReferenceStrandCaptureDescription* StrandsOrNull = nullptr;
};
/// Renderer-scoped progressive job identity; copies borrow, Release cancels future
/// work and detaches accepted query uses through their native completion.
struct ReferenceCapture final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Private registry access; applications cannot construct capture identities.
    friend struct internal::Access;
};
/// Raw unexposed linear means and sample count for one top-left-oriented pixel.
/// AOVs sum to Radiance: primary visible emission/sky, first-surface direct transport,
/// and later indirect transport. With ShouldGroupByStrand, Direct includes every single-ID
/// path and Indirect requires at least two different IDs. Overlays, denoising and tone mapping are excluded.
struct ReferencePixel final
{
    /// Scene-linear RGB mean, zero while Samples is zero.
    ludus::foundation::math::Vector3 Radiance{};
    /// Primary visible emission/environment mean.
    ludus::foundation::math::Vector3 Emission{};
    /// First-surface direct lighting mean, including BSDF-hit emitters/environment.
    ludus::foundation::math::Vector3 Direct{};
    /// Later-surface transport mean.
    ludus::foundation::math::Vector3 Indirect{};
    /// Committed samples; failed or uncommitted tile work never increments it.
    ludus::foundation::uint32 Samples = 0;
};
/// Validation stage that rejected an uncommitted reference path or tile.
/// This records a failure, never an ordinary zero-contribution or null BSDF sample.
enum class ReferenceFailure : ludus::foundation::uint8
{
    /// No path validation failure has been recorded.
    None,
    /// Traversal returned an invalid distance, barycentric coordinate or primitive identity.
    InvalidHit,
    /// The competing emissive-surface density was negative or nonfinite.
    InvalidEmitterPdf,
    /// Decoding authored surface parameters failed.
    InvalidSurfaceParameters,
    /// A light proposal had an invalid density or radiance.
    InvalidLightSample,
    /// Evaluation of the surface scattering function failed.
    InvalidBsdfEvaluation,
    /// The weighted direct-light contribution was negative or nonfinite.
    InvalidDirectContribution,
    /// Offsetting or constructing the finite visibility segment failed.
    InvalidShadowSegment,
    /// Sampling the surface scattering function failed.
    InvalidBsdfSample,
    /// Updated path throughput was negative or nonfinite.
    InvalidThroughput,
    /// A generated ray origin was nonfinite or outside the admitted world range.
    InvalidRayOrigin,
    /// Accumulated path radiance was negative or nonfinite.
    InvalidRadiance,
    /// Publishing the tile would overflow its accumulated pixel sums.
    InvalidAccumulation,
    /// Constructing a camera ray from the admitted projection failed.
    InvalidCameraRay,
    /// The compute shader received an incompatible packed scene layout.
    InvalidSceneLayout,
    /// The GPU traversal exhausted its bounded pending-node stack.
    TraversalCapacityExceeded,
    /// An optical interaction region contains too many triangles, or a UtdMultipleEdgeDiffraction leg holds more than
    /// eight candidate edges or candidates in more than three regions; no partial connection was published.
    OpticalRegionCapacity,
    /// Optical propagation or ballistic escape exhausted the bounded interaction steps.
    OpticalPropagationCapacity,
    /// A segment's ordered medium-boundary crossings left the inside count outside {0, 1}.
    InvalidMediumCrossing,
    /// An optical connection relayed through glass found the dielectrics on one of its legs disagreeing about the
    /// leg's medium (touching or nested glass of different indices), or more specular events than it admits.
    OpticalInterface,
};

/// Bounded capture progress, reproducibility and failure evidence.
struct ReferenceCaptureInfo final
{
    /// Explicit selected traversal; NativeQueries never denotes a CPU fallback.
    ReferenceTraversal Traversal = ReferenceTraversal::NativeQueries;
    /// RGB surface/integrator schema: version 4 records emitter sidedness and
    /// weighted area samples; earlier surface-map/range semantics are preserved.
    ludus::foundation::uint32 ProfileVersion = LIGHTING_PROFILE_VERSION;
    /// Frozen Philox address and dimension convention version: 1 for UniformArea (8
    /// dimensions per bounce), 2 for ResampledProjectedSolidAngle and 3 for
    /// ResampledFormFactor (128 per bounce), and 4 for SeparateDirectional (UniformArea
    /// addresses plus one independent directional draw per bounce).
    ludus::foundation::uint32 SamplerVersion = 1;
    /// The capture's direct-light next-event estimator.
    ReferenceLightSampling LightSampling = ReferenceLightSampling::UniformArea;
    /// The capture's declared reflection integral of GGX lobes.
    ReferenceMaterialProfile MaterialProfile = ReferenceMaterialProfile::SingleScattering;
    /// The capture's proposal mapping for directional (anisotropic) GGX visible-normal sampling.
    ReferenceVisibleNormalProposal VisibleNormalProposal = ReferenceVisibleNormalProposal::DiskWarp;
    /// Original capture seed.
    ludus::foundation::uint64 Seed = 0;
    /// Nonwrapping accepted integral revision; changes reset every pixel's accumulation.
    ludus::foundation::uint64 Revision = 1;
    /// Non-cryptographic frozen scene/content fingerprint, low 64 bits; diagnostic,
    /// never the sole identity or accumulation-invalidation key.
    ludus::foundation::uint64 SceneFingerprintLow = 0;
    /// High 64 bits of the same versioned canonical-content fingerprint.
    ludus::foundation::uint64 SceneFingerprintHigh = 0;
    /// Physical image width.
    ludus::foundation::uint32 Width = 0;
    /// Physical image height.
    ludus::foundation::uint32 Height = 0;
    /// Row bands per sample for GpuCompute, zero for other traversals.
    ludus::foundation::uint32 GpuBandCount = 0;
    /// Accepted transport submissions for this revision, including unfinished samples and retries.
    ludus::foundation::uint64 GpuTransportDispatches = 0;
    /// Smallest committed pixel count. GPU-compute counts update after the final band's reduction.
    ludus::foundation::uint32 MinimumSamples = 0;
    /// Largest committed pixel count; tile progress may temporarily differ.
    ludus::foundation::uint32 MaximumSamples = 0;
    /// Desired per-pixel completion target.
    ludus::foundation::uint32 TargetSamples = 0;
    /// Declared truncated scattering depth.
    ludus::foundation::uint32 MaxDepth = 0;
    /// Committed path samples across all pixels.
    ludus::foundation::uint64 CommittedSamples = 0;
    /// Accepted primary/continuation queries, excluding visibility queries.
    ludus::foundation::uint64 ClosestQueries = 0;
    /// Accepted opacity-filtered visibility queries. A shadow segment that crosses panes counts once.
    ludus::foundation::uint64 VisibilityQueries = 0;
    /// Zero-area world triangles retained for stable source primitive identity but omitted from transport.
    /// Their presence does not reject an otherwise valid scene. Matches across CPU and GPU reference paths.
    foundation::uint64 SkippedTriangles = 0;
    /// Ordinary null BSDF proposals; no density renormalization or sample dropping.
    ludus::foundation::uint64 NullBsdfSamples = 0;
    /// Paths ended by compensated roulette.
    ludus::foundation::uint64 RouletteTerminations = 0;
    /// Path samples in which solid glass blocked a directional, point, spot or analytic area light that no opaque
    /// surface blocks. The capture misses that light: shadow rays cross thin panes, but refraction at solid glass bends
    /// the path to the light. A segment that crosses more than 64 dielectric triangles counts too. Zero for optical and
    /// strand captures, whose connections do not cross panes.
    ludus::foundation::uint64 GlassBlockedLightSamples = 0;
    /// Invalid PDF/nonfinite contributions; any such event fails the uncommitted tile.
    ludus::foundation::uint64 InvalidContributions = 0;
    /// Pixel index of the last invalid contribution, meaningful only after failure.
    ludus::foundation::uint32 FailurePixel = 0;
    /// Scattering depth of the last invalid contribution.
    ludus::foundation::uint32 FailureDepth = 0;
    /// Validation stage of the last invalid contribution; None until a path check fails.
    ReferenceFailure Failure = ReferenceFailure::None;
    /// Zero-based sample index of that path; meaningful when InvalidContributions is nonzero.
    ludus::foundation::uint32 FailureSample = 0;
    /// Renderer-owned CPU bytes retained by this job, excluding shared mesh/texture bytes.
    ludus::foundation::usize CpuBytes = 0;
    /// False while native builds/query results or further samples are outstanding.
    bool Complete = false;
};
} // namespace ludus::graphics::renderer
