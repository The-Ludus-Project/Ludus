// The H4 hair cook: its stages, file binding, failure reports and product readers.
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

#include <ludus/content/procedural/character/human_hair.h>

#include "internal/human_hair_model.h"
#include "internal/human_slot_mesh.h"
#include "internal/human_stage.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using foundation::Array;
using namespace foundation::math;

constexpr uint32 HAIR_VERSION = 1;
constexpr uint32 FIT_OPERATOR = 0x48484654;        // HHFT
constexpr uint32 CHECK_OPERATOR = 0x4848434B;      // HHCK
constexpr uint32 STRAND_OPERATOR = 0x48485354;     // HHST
constexpr uint32 DEFINITION_OPERATOR = 0x48484446; // HHDF
constexpr uint32 HAIR_SCOPE = 1;

/// Plan indices; the persistent stage ID is the index plus one. Fit and check stages follow HumanHairRegion order.
constexpr usize FIRST_FIT_INDEX = 0;
constexpr usize FIRST_CHECK_INDEX = FIRST_FIT_INDEX + HUMAN_HAIR_REGION_COUNT;
constexpr usize TEXTURE_INDEX = FIRST_CHECK_INDEX + HUMAN_HAIR_REGION_COUNT;
constexpr usize DEFINITION_INDEX = TEXTURE_INDEX + 1;
constexpr usize PLAN_STAGES = DEFINITION_INDEX + 1;

/// Assets of the texture stage.
constexpr uint32 COVERAGE_ASSET = 0;
constexpr uint32 SHADE_ASSET = 1;
constexpr usize STRAND_ASSETS = 2;
constexpr usize RGBA_CHANNELS = 4;
/// Most vertices and triangles of one region's mesh.
constexpr usize MAX_HAIR_VERTICES = MAX_HUMAN_HAIR_CARDS * MAX_HUMAN_HAIR_ROWS * CARD_COLUMNS;
constexpr usize MAX_HAIR_TRIANGLES = MAX_HAIR_VERTICES;

constexpr StaticArray<std::string_view, HUMAN_HAIR_REGION_COUNT> REGION_IDS{
    {"scalp", "brows", "lashes", "facial-hair"}};
constexpr StaticArray<std::string_view, HUMAN_HAIR_REGION_COUNT> SLOT_NAMES{{"Hair", "Brows", "Lashes", "Facial hair"}};

/// A stage kernel that keeps the failed check for the cook's report.
class HairKernel : public GenerationStageKernel
{
public:
    /// The check that failed in the last execution.
    [[nodiscard]] LUDUS_INLINE const HairFailure& GetFailure() const noexcept
    {
        return mFailure;
    }

protected:
    void setFailure(const HairFailure& failure) noexcept
    {
        mFailure = failure;
    }

private:
    HairFailure mFailure;
};

template <usize COUNT>
void WriteVectors(const StaticArray<Vector3d, COUNT>& values, GenerationByteWriter& inoutWriter) noexcept
{
    for (const Vector3d& value : values)
    {
        WriteVector(value, inoutWriter);
    }
}

template <usize COUNT>
void ReadVectors(GenerationByteReader& inoutReader, StaticArray<Vector3d, COUNT>& outValues) noexcept
{
    for (Vector3d& value : outValues)
    {
        value = ReadVector(inoutReader);
    }
}

// Fit product: parameter digest, card count and, unless the region is excluded, the mesh and one record per card.
bool TryReadFit(const GenerationDigest& parameters,
                Input product,
                MeshSpan& outMesh,
                Array<HumanHairCard>& outCards) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters)
    {
        return false;
    }
    const uint32 count = reader.ReadUInt32();
    if (reader.HasFailed() == true || count > MAX_HUMAN_HAIR_CARDS || outCards.TryResize(count) == false)
    {
        return false;
    }
    if (count == 0)
    {
        return reader.IsAtEnd();
    }
    if (TryReadMeshSpan(product, MAX_HAIR_VERTICES, MAX_HAIR_TRIANGLES, reader, outMesh) == false)
    {
        return false;
    }
    uint32 vertices = 0;
    for (HumanHairCard& card : outCards)
    {
        card.SkinTriangle = reader.ReadUInt32();
        card.Weights = ReadVector(reader);
        const uint8 frame = reader.ReadUInt8();
        card.Root = ReadVector(reader);
        card.AxisX = ReadVector(reader);
        card.AxisY = ReadVector(reader);
        card.AxisZ = ReadVector(reader);
        card.RowCount = reader.ReadUInt32();
        if (reader.HasFailed() == true || frame > static_cast<uint8>(HumanHairFrame::RightLid) ||
            card.RowCount > MAX_HUMAN_HAIR_ROWS)
        {
            return false;
        }
        card.Frame = static_cast<HumanHairFrame>(frame);
        card.FirstVertex = vertices;
        vertices += card.RowCount * static_cast<uint32>(CARD_COLUMNS);
    }
    return vertices == outMesh.VertexCount && reader.IsAtEnd() == true;
}

bool TryDecodeFit(const GenerationDigest& parameters, Input product, HumanHairMesh& outMesh) noexcept
{
    MeshSpan span;
    return TryReadFit(parameters, product, span, outMesh.Cards) == true &&
           (outMesh.Cards.IsEmpty() == true || TryDecodeMesh(span, outMesh.Mesh) == true);
}

// Places a region's cards. The parameters hold the cards and only the points their roots and frames use, so an edit
// elsewhere on the face keeps the stage's key.
class FitKernel final : public HairKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        HairCards cards;
        Array<HairAnchor> anchors;
        if (TryReadHairCards(reader, cards) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize i = 0; i < cards.Cards.GetSize(); ++i)
        {
            HairAnchor anchor;
            ReadVectors(reader, anchor.Corners);
            ReadVectors(reader, anchor.Frame);
            if (anchors.TryAdd(anchor) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
        }
        if (reader.IsAtEnd() == false)
        {
            return GenerationStatus::InvalidInput;
        }
        HumanHairMesh mesh;
        HairFailure failure;
        if (TryFitHairCards(cards, anchors, mesh, failure) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanHairIssue::None)
        {
            setFailure(failure);
            return GenerationStatus::ConstraintFailed;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        outProduct.WriteUInt32(static_cast<uint32>(mesh.Cards.GetSize()));
        if (mesh.Cards.IsEmpty() == false)
        {
            WriteMesh(mesh.Mesh, outProduct);
        }
        for (const HumanHairCard& card : mesh.Cards)
        {
            outProduct.WriteUInt32(card.SkinTriangle);
            WriteVector(card.Weights, outProduct);
            outProduct.WriteUInt8(static_cast<uint8>(card.Frame));
            WriteVector(card.Root, outProduct);
            WriteVector(card.AxisX, outProduct);
            WriteVector(card.AxisY, outProduct);
            WriteVector(card.AxisZ, outProduct);
            outProduct.WriteUInt32(card.RowCount);
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        MeshSpan mesh;
        Array<HumanHairCard> cards;
        return TryReadFit(ComputeGenerationDigest(View(stage.Parameters)), product, mesh, cards);
    }
};

void WriteSubject(const HairSubject& subject, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(subject.Triangles.GetSize()));
    for (const Triangle& triangle : subject.Triangles)
    {
        for (uint32 corner : triangle)
        {
            inoutWriter.WriteUInt32(corner);
        }
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(subject.Groups.GetSize()));
    for (uint32 group : subject.Groups)
    {
        inoutWriter.WriteUInt32(group);
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(subject.Poses.GetSize()));
    for (const HairPose& pose : subject.Poses)
    {
        WritePoints(pose.Skin, inoutWriter);
        for (usize eye = 0; eye < EYE_COUNT; ++eye)
        {
            WriteVectors(pose.Lids[eye], inoutWriter);
            WriteVector(pose.Globes[eye].Center, inoutWriter);
            WriteFloat(pose.Globes[eye].Radius, inoutWriter);
        }
        for (const HeadOutline& outline : pose.Outlines)
        {
            WriteFloat(outline.MinimumX, inoutWriter);
            WriteFloat(outline.MaximumX, inoutWriter);
            WriteFloat(outline.MaximumY, inoutWriter);
        }
    }
}

bool TryReadSubject(GenerationByteReader& inoutReader, HairSubject& outSubject) noexcept
{
    const uint32 triangleCount = inoutReader.ReadUInt32();
    if (triangleCount > MAX_HUMAN_SURFACE_TRIANGLES || outSubject.Triangles.TryResize(triangleCount) == false)
    {
        return false;
    }
    for (Triangle& triangle : outSubject.Triangles)
    {
        for (uint32& corner : triangle)
        {
            corner = inoutReader.ReadUInt32();
        }
    }
    const uint32 vertexCount = inoutReader.ReadUInt32();
    if (vertexCount > MAX_HUMAN_SURFACE_VERTICES || outSubject.Groups.TryResize(vertexCount) == false)
    {
        return false;
    }
    bool isValid = true;
    for (uint32& group : outSubject.Groups)
    {
        group = inoutReader.ReadUInt32();
        isValid = isValid == true && group < vertexCount;
    }
    for (const Triangle& triangle : outSubject.Triangles)
    {
        isValid =
            isValid == true && triangle[0] < vertexCount && triangle[1] < vertexCount && triangle[2] < vertexCount;
    }
    const uint32 poseCount = inoutReader.ReadUInt32();
    if (isValid == false || poseCount > MAX_HUMAN_HAIR_FITS)
    {
        return false;
    }
    for (uint32 i = 0; i < poseCount; ++i)
    {
        HairPose pose;
        if (TryReadPoints(inoutReader, vertexCount, pose.Skin) == false || pose.Skin.GetSize() != vertexCount)
        {
            return false;
        }
        for (usize eye = 0; eye < EYE_COUNT; ++eye)
        {
            ReadVectors(inoutReader, pose.Lids[eye]);
            pose.Globes[eye].Center = ReadVector(inoutReader);
            pose.Globes[eye].Radius = ReadFloat(inoutReader);
        }
        for (HeadOutline& outline : pose.Outlines)
        {
            outline.MinimumX = ReadFloat(inoutReader);
            outline.MaximumX = ReadFloat(inoutReader);
            outline.MaximumY = ReadFloat(inoutReader);
        }
        if (outSubject.Poses.TryAdd(Move(pose)) == false)
        {
            return false;
        }
    }
    return inoutReader.HasFailed() == false;
}

// Check product: parameter digest, fit product digest, expression count and the measurements of each expression.
bool TryReadFits(const GenerationDigest& parameters,
                 const GenerationDigest& fit,
                 Input product,
                 HairFits& outFits) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters || reader.ReadDigest() != fit)
    {
        return false;
    }
    outFits.Count = reader.ReadUInt32();
    if (reader.HasFailed() == true || outFits.Count > MAX_HUMAN_HAIR_FITS)
    {
        return false;
    }
    for (usize i = 0; i < outFits.Count; ++i)
    {
        HumanHairFit& measured = outFits.Fits[i];
        measured.RootGap = ReadFloat(reader);
        measured.RootPenetration = ReadFloat(reader);
        measured.CardPenetration = ReadFloat(reader);
        measured.EyePenetration = ReadFloat(reader);
        for (float64& reach : measured.Silhouette)
        {
            reach = ReadFloat(reader);
        }
    }
    return reader.IsAtEnd();
}

// Measures the fitted cards against the skin, eyes and outline in the neutral expression and every pose test.
class CheckKernel final : public HairKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        HumanHairLimits limits;
        limits.RootGap = ReadFloat(reader);
        limits.RootPenetration = ReadFloat(reader);
        limits.CardPenetration = ReadFloat(reader);
        limits.EyePenetration = ReadFloat(reader);
        limits.Silhouette = ReadFloat(reader);
        HairSubject subject;
        HairCards cards;
        HumanHairMesh fitted;
        if (TryReadSubject(reader, subject) == false || TryReadHairCards(reader, cards) == false ||
            reader.IsAtEnd() == false || inputs.GetSize() != 1)
        {
            return GenerationStatus::InvalidInput;
        }
        GenerationByteReader fitReader(inputs[0]);
        if (TryDecodeFit(fitReader.ReadDigest(), inputs[0], fitted) == false ||
            fitted.Cards.GetSize() != cards.Cards.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        HairFits fits;
        HairFailure failure;
        if (TryMeasureHair(cards, subject, limits, &fitted, fits, failure) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanHairIssue::None)
        {
            setFailure(failure);
            return GenerationStatus::ConstraintFailed;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        outProduct.WriteDigest(ComputeGenerationDigest(inputs[0]));
        outProduct.WriteUInt32(static_cast<uint32>(fits.Count));
        for (usize i = 0; i < fits.Count; ++i)
        {
            const HumanHairFit& measured = fits.Fits[i];
            WriteFloat(measured.RootGap, outProduct);
            WriteFloat(measured.RootPenetration, outProduct);
            WriteFloat(measured.CardPenetration, outProduct);
            WriteFloat(measured.EyePenetration, outProduct);
            for (float64 reach : measured.Silhouette)
            {
                WriteFloat(reach, outProduct);
            }
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        HairFits fits;
        return inputs.GetSize() == 1 && TryReadFits(ComputeGenerationDigest(View(stage.Parameters)),
                                                    ComputeGenerationDigest(inputs[0]),
                                                    product,
                                                    fits) == true;
    }
};

// Texture product: parameter digest, size and RGBA texels.
bool TryReadStrands(const GenerationDigest& parameters, Input product, uint32& outSize, Input& outTexels) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters)
    {
        return false;
    }
    outSize = reader.ReadUInt32();
    const usize byteCount = usize{outSize} * outSize * RGBA_CHANNELS;
    if (reader.HasFailed() == true || outSize == 0 || outSize > MAX_HUMAN_MAP_SIZE ||
        reader.GetRemainingSize() != byteCount)
    {
        return false;
    }
    outTexels = {product.GetDataOrNull() + (product.GetSize() - byteCount), byteCount};
    return true;
}

// Packs the shade map into the colour channels and the coverage map into alpha.
class StrandKernel final : public HairKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        const uint32 size = reader.ReadUInt32();
        MapTexels coverage;
        MapTexels shade;
        if (reader.IsAtEnd() == false || size == 0 || size > MAX_HUMAN_MAP_SIZE ||
            stage.Assets.GetSize() != STRAND_ASSETS ||
            TryReadMapTexels(stage.Assets[COVERAGE_ASSET].Bytes, size, 1, coverage) == false ||
            TryReadMapTexels(stage.Assets[SHADE_ASSET].Bytes, size, 1, shade) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        outProduct.WriteUInt32(size);
        for (usize texel = 0; texel < coverage.Texels.GetSize(); ++texel)
        {
            for (usize channel = 0; channel < COLOR_CHANNELS; ++channel)
            {
                outProduct.WriteUInt8(shade.Texels[texel]);
            }
            outProduct.WriteUInt8(coverage.Texels[texel]);
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        uint32 size = 0;
        Input texels;
        return TryReadStrands(ComputeGenerationDigest(View(stage.Parameters)), product, size, texels);
    }
};

/// Parsed inputs of one cook.
struct HairInputs final
{
    FaceInputs Face;
    FaceSurface Shaped;
    SurfaceModel Surface;
    HairModel Model;
    HairChoices Choices;
    StaticArray<HairCards, HUMAN_HAIR_REGION_COUNT> Cards{};
    Input Coverage;
    Input Shade;
};

const HumanHairFile* FindFile(BorrowedView<const HumanHairFile> files, std::string_view file) noexcept
{
    for (usize i = 0; i < files.GetSize(); ++i)
    {
        if (files[i].File == file)
        {
            return &files[i];
        }
    }
    return nullptr;
}

// Find a declared file among the supplied ones and check its size and digest.
GenerationStatus ConnectFile(BorrowedView<const HumanHairFile> files,
                             const ResourcePath& file,
                             const GenerationDigest& content,
                             usize limit,
                             HumanHairDocument document,
                             Input& outBytes,
                             HumanHairReport& outReport) noexcept
{
    const HumanHairFile* const inputOrNull = FindFile(files, file.View());
    HumanHairIssue issue = HumanHairIssue::None;
    GenerationStatus status = GenerationStatus::ConstraintFailed;
    if (inputOrNull == nullptr || inputOrNull->Bytes.IsValid() == false)
    {
        issue = HumanHairIssue::MissingFile;
    }
    else if (inputOrNull->Bytes.GetSize() > limit)
    {
        status = GenerationStatus::CapacityExceeded;
    }
    else if (ComputeGenerationDigest(inputOrNull->Bytes) != content)
    {
        issue = HumanHairIssue::ChangedFile;
    }
    else
    {
        outBytes = inputOrNull->Bytes;
        return GenerationStatus::Success;
    }
    outReport.File = file;
    return RejectHair(document, issue, status, outReport);
}

GenerationStatus ConnectMap(BorrowedView<const HumanHairFile> files,
                            const HairModel& model,
                            uint32 index,
                            bool isSrgb,
                            Input& outBytes,
                            HumanHairReport& outReport) noexcept
{
    const SurfaceMap& map = model.Maps[index];
    MapTexels texels;
    // One texture combines both maps, so they share a size and strand layout.
    if (map.Channels != 1 || map.IsSrgb != isSrgb || map.UvRevision.View() != model.UvRevision.View() ||
        map.Size != model.Maps[model.CoverageMap].Size)
    {
        outReport.File = map.File;
        return RejectHair(HumanHairDocument::Map,
                          HumanHairIssue::InvalidMap,
                          GenerationStatus::ConstraintFailed,
                          outReport);
    }
    const GenerationStatus status =
        ConnectFile(files, map.File, map.Content, MAX_HUMAN_MAP_BYTES, HumanHairDocument::Map, outBytes, outReport);
    if (status == GenerationStatus::Success && TryReadMapTexels(outBytes, map.Size, 1, texels) == false)
    {
        outReport.File = map.File;
        return RejectHair(HumanHairDocument::Map,
                          HumanHairIssue::InvalidMap,
                          GenerationStatus::ConstraintFailed,
                          outReport);
    }
    return status;
}

void DescribeChoice(const HairInputs& parsed, HumanHairRegion region, HumanHairReport& outReport) noexcept
{
    const HairChoice& choice = parsed.Choices.Regions[static_cast<usize>(region)];
    outReport.Region = region;
    outReport.Style = parsed.Model.Parts[choice.Part].Id;
    outReport.IsLocked = choice.IsLocked;
}

// Connect and parse the chosen parts and the strand maps.
GenerationStatus
ConnectLibrary(BorrowedView<const HumanHairFile> files, HairInputs& inoutParsed, HumanHairReport& outReport) noexcept
{
    const HairModel& model = inoutParsed.Model;
    GenerationStatus status = GenerationStatus::Success;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const uint32 index = inoutParsed.Choices.Regions[i].Part;
        if (index == NO_INDEX)
        {
            continue;
        }
        const HairPart& part = model.Parts[index];
        Input bytes;
        status = ConnectFile(files,
                             part.File,
                             part.Content,
                             MAX_HUMAN_HAIR_PART_BYTES,
                             HumanHairDocument::Part,
                             bytes,
                             outReport);
        if (status == GenerationStatus::Success)
        {
            status = TryReadHairPart(bytes, model, part, inoutParsed.Cards[i]);
            if (status == GenerationStatus::InvalidInput)
            {
                outReport.File = part.File;
                RejectHair(HumanHairDocument::Part, HumanHairIssue::InvalidDocument, status, outReport);
            }
        }
        if (status != GenerationStatus::Success)
        {
            DescribeChoice(inoutParsed, static_cast<HumanHairRegion>(i), outReport);
            return status;
        }
    }
    status = ConnectMap(files, model, model.CoverageMap, false, inoutParsed.Coverage, outReport);
    return status == GenerationStatus::Success
               ? ConnectMap(files, model, model.ShadeMap, true, inoutParsed.Shade, outReport)
               : status;
}

bool IsAuthoredFor(const HairModel& model, const FaceInputs& face, const SurfaceModel& surface) noexcept
{
    return model.Family.View() == face.Body.Family.Family && model.FamilyRevision == face.Body.Family.Revision &&
           model.Face.View() == face.Model.Face.View() && model.FaceRevision == face.Model.Revision &&
           model.Surface.View() == surface.Surface.View() && model.SurfaceRevision == surface.Revision &&
           model.SurfaceLayout == surface.Layout;
}

GenerationStatus ReadInputs(const HumanHairInputs& inputs,
                            const HumanFace& face,
                            HairInputs& outParsed,
                            HumanHairReport& outReport) noexcept
{
    GenerationStatus status = ReadShapedFace(inputs.Face, face, outParsed.Face, outParsed.Shaped, outReport.Appearance);
    if (status == GenerationStatus::Success)
    {
        status =
            TryReadSurface(inputs.Surface, outParsed.Face, inputs.SurfaceMesh, outParsed.Surface, outReport.Appearance);
    }
    if (status != GenerationStatus::Success)
    {
        const HumanHairIssue issue = outReport.Appearance.Issue == HumanAppearanceIssue::None
                                         ? HumanHairIssue::None
                                         : HumanHairIssue::InvalidAppearance;
        return RejectHair(HumanHairDocument::Appearance, issue, status, outReport);
    }
    status = TryReadHairLibrary(inputs.Library, outParsed.Model, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (IsAuthoredFor(outParsed.Model, outParsed.Face, outParsed.Surface) == false)
    {
        return RejectHair(HumanHairDocument::Library,
                          HumanHairIssue::StaleLibrary,
                          GenerationStatus::ConstraintFailed,
                          outReport);
    }
    if (outParsed.Model.TriangleCoverage.GetSize() > outParsed.Surface.Parts[SKIN_PART].Triangles.GetSize())
    {
        return RejectHair(HumanHairDocument::Library,
                          HumanHairIssue::InvalidDocument,
                          GenerationStatus::InvalidInput,
                          outReport);
    }
    status = TryReadHairRecipe(inputs.Recipe, outParsed.Model, outParsed.Choices, outReport);
    return status == GenerationStatus::Success ? ConnectLibrary(inputs.Files, outParsed, outReport) : status;
}

// The skin, lids, eyes and outline of one evaluated expression; false on allocation failure.
bool TryAddPose(const HairInputs& parsed, const FaceSurface& shaped, HairSubject& inoutSubject) noexcept
{
    const auto getFeature = [&shaped](HumanFaceFeature feature) noexcept -> Vector3d {
        return shaped.Features[static_cast<usize>(feature)];
    };
    HairPose pose;
    Array<Vector3d> anchors;
    if (TryJoinAnchors(shaped.Points, shaped.Features, anchors) == false ||
        TryEvaluatePart(parsed.Surface.Parts[SKIN_PART], anchors, pose.Skin) == false)
    {
        return false;
    }
    pose.Lids[0] = {{getFeature(HumanFaceFeature::LeftGlobe),
                     getFeature(HumanFaceFeature::LeftUpperLid),
                     getFeature(HumanFaceFeature::LeftOuterCanthus)}};
    pose.Lids[1] = {{getFeature(HumanFaceFeature::RightGlobe),
                     getFeature(HumanFaceFeature::RightUpperLid),
                     getFeature(HumanFaceFeature::RightOuterCanthus)}};
    pose.Globes[0] = {getFeature(HumanFaceFeature::LeftGlobe),
                      MeasureGlobeRadius(shaped.Features, HumanFaceFeature::LeftGlobe)};
    pose.Globes[1] = {getFeature(HumanFaceFeature::RightGlobe),
                      MeasureGlobeRadius(shaped.Features, HumanFaceFeature::RightGlobe)};
    const FaceModel& model = parsed.Face.Model;
    for (usize camera = 0; camera < HUMAN_FACE_CAMERA_COUNT; ++camera)
    {
        HeadOutline& outline = pose.Outlines[camera];
        outline = {MAX_COORDINATE_METRES, -MAX_COORDINATE_METRES, -MAX_COORDINATE_METRES};
        for (const Array<uint32>* vertices : {&model.Neck, &model.Region})
        {
            for (uint32 vertex : *vertices)
            {
                const Vector3d image =
                    ProjectHumanFacePoint(shaped.Points[vertex], static_cast<HumanFaceCamera>(camera));
                outline.MinimumX = Min(outline.MinimumX, image.X);
                outline.MaximumX = Max(outline.MaximumX, image.X);
                outline.MaximumY = Max(outline.MaximumY, image.Y);
            }
        }
    }
    return inoutSubject.Poses.TryAdd(Move(pose));
}

bool TryBeginSubject(const HairInputs& parsed, HairSubject& outSubject) noexcept
{
    const SurfacePart& skin = parsed.Surface.Parts[SKIN_PART];
    return outSubject.Triangles.TryAddRange({skin.Triangles.GetData(), skin.Triangles.GetSize()}) == true &&
           TryGroupVertices(skin, outSubject.Groups) == true;
}

// The neutral expression and every pose test of the face; false on allocation failure.
bool TryBuildSubject(const HairInputs& parsed, HairSubject& outSubject) noexcept
{
    if (TryBeginSubject(parsed, outSubject) == false || TryAddPose(parsed, parsed.Shaped, outSubject) == false)
    {
        return false;
    }
    const FaceModel& model = parsed.Face.Model;
    for (const FacePoseTest& test : model.PoseTests)
    {
        FaceSurface shaped;
        if (TryEvaluateFace(model, WithExpressions(model, parsed.Face.Identity, test.Weights), shaped) == false ||
            TryAddPose(parsed, shaped, outSubject) == false)
        {
            return false;
        }
    }
    return true;
}

// The recipe's choices and factors, before the fits exist.
HumanHair ResolveHair(const HairInputs& parsed) noexcept
{
    const HairModel& model = parsed.Model;
    HumanHair hair;
    hair.Library = model.Library;
    hair.LibraryRevision = model.Revision;
    hair.Attribution = model.Attribution;
    hair.License = model.License;
    hair.Hairline = model.Hairlines[parsed.Choices.Hairline].Id;
    hair.UvRevision = model.UvRevision;
    hair.AlphaCutoff = model.AlphaCutoff;
    hair.FacePositions = DigestPositions(parsed.Shaped.Points);
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HairChoice& choice = parsed.Choices.Regions[i];
        HumanHairAssignment& region = hair.Regions[i];
        region.Limits = model.Limits[i];
        region.IsExcluded = choice.Part == NO_INDEX;
        if (region.IsExcluded == true)
        {
            continue;
        }
        region.Style = model.Parts[choice.Part].Id;
        region.FitRevision = model.Parts[choice.Part].Revision;
        region.IsLocked = choice.IsLocked;
        region.Dye = model.Dyes[choice.Dye].Id;
        region.BaseColor = model.Dyes[choice.Dye].BaseColor;
        region.Roughness = model.Dyes[choice.Dye].Roughness;
    }
    return hair;
}

void WriteDefinitionParameters(const HairInputs& parsed,
                               const HumanHair& hair,
                               GenerationByteWriter& outWriter) noexcept
{
    const HairModel& model = parsed.Model;
    for (std::string_view text : {model.Family.View(),
                                  model.Face.View(),
                                  model.Surface.View(),
                                  model.Library.View(),
                                  model.Attribution.View(),
                                  model.License.View(),
                                  hair.Hairline.View(),
                                  hair.UvRevision.View()})
    {
        WriteText(text, outWriter);
    }
    outWriter.WriteUInt64(model.Revision);
    outWriter.WriteDigest(hair.FacePositions);
    WriteFloat(hair.AlphaCutoff, outWriter);
    for (const HumanHairAssignment& region : hair.Regions)
    {
        outWriter.WriteUInt8(region.IsExcluded == true ? 1 : 0);
        WriteText(region.Style.View(), outWriter);
        outWriter.WriteUInt64(region.FitRevision);
        outWriter.WriteUInt8(region.IsLocked == true ? 1 : 0);
        WriteText(region.Dye.View(), outWriter);
        WriteVector(region.BaseColor, outWriter);
        WriteFloat(region.Roughness, outWriter);
    }
}

using Plan = StaticArray<GenerationStage, PLAN_STAGES>;

/// The kernels of one cook, kept until its report is written.
struct PlanKernels final
{
    StaticArray<FitKernel, HUMAN_HAIR_REGION_COUNT> Fits{};
    StaticArray<CheckKernel, HUMAN_HAIR_REGION_COUNT> Checks{};
    StrandKernel Strands;
    BindingKernel Definition;
};

void InitializeStage(usize index, GenerationStageKernel& inoutKernel, uint32 stageOperator, Plan& inoutPlan) noexcept
{
    GenerationStage& stage = inoutPlan[index];
    stage.Scope = HAIR_SCOPE;
    stage.Stage = static_cast<uint32>(index + 1);
    stage.Operator = stageOperator;
    stage.OperatorVersion = HAIR_VERSION;
    stage.Schema = HAIR_VERSION;
    stage.KernelOrNull = &inoutKernel;
}

bool TryAddRegionStages(const HairInputs& parsed, const HairSubject& subject, usize region, Plan& inoutPlan) noexcept
{
    const HairCards& cards = parsed.Cards[region];
    GenerationByteWriter fit;
    WriteHairCards(cards, fit);
    for (const HairCard& card : cards.Cards)
    {
        const HairAnchor anchor = ResolveHairAnchor(card, subject.Triangles, subject.Poses[0]);
        WriteVectors(anchor.Corners, fit);
        WriteVectors(anchor.Frame, fit);
    }
    const HumanHairLimits& limits = parsed.Model.Limits[region];
    GenerationByteWriter check;
    for (float64 limit :
         {limits.RootGap, limits.RootPenetration, limits.CardPenetration, limits.EyePenetration, limits.Silhouette})
    {
        WriteFloat(limit, check);
    }
    WriteSubject(subject, check);
    WriteHairCards(cards, check);
    GenerationStage& checkStage = inoutPlan[FIRST_CHECK_INDEX + region];
    return TrySetParameters(fit, inoutPlan[FIRST_FIT_INDEX + region]) == true &&
           TrySetParameters(check, checkStage) == true && checkStage.Inputs.TryAdd(FIRST_FIT_INDEX + region) == true &&
           inoutPlan[DEFINITION_INDEX].Inputs.TryAdd(FIRST_CHECK_INDEX + region) == true;
}

bool TryBuildPlan(const HairInputs& parsed,
                  const HairSubject& subject,
                  const HumanHair& hair,
                  PlanKernels& inoutKernels,
                  Plan& outPlan) noexcept
{
    InitializeStage(TEXTURE_INDEX, inoutKernels.Strands, STRAND_OPERATOR, outPlan);
    InitializeStage(DEFINITION_INDEX, inoutKernels.Definition, DEFINITION_OPERATOR, outPlan);
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        InitializeStage(FIRST_FIT_INDEX + i, inoutKernels.Fits[i], FIT_OPERATOR, outPlan);
        InitializeStage(FIRST_CHECK_INDEX + i, inoutKernels.Checks[i], CHECK_OPERATOR, outPlan);
        if (TryAddRegionStages(parsed, subject, i, outPlan) == false)
        {
            return false;
        }
    }
    GenerationByteWriter strands;
    strands.WriteUInt32(parsed.Model.Maps[parsed.Model.CoverageMap].Size);
    GenerationByteWriter definition;
    WriteDefinitionParameters(parsed, hair, definition);
    GenerationStage& texture = outPlan[TEXTURE_INDEX];
    return TrySetParameters(strands, texture) == true &&
           texture.Assets.TryAdd({COVERAGE_ASSET, parsed.Coverage}) == true &&
           texture.Assets.TryAdd({SHADE_ASSET, parsed.Shade}) == true &&
           TrySetParameters(definition, outPlan[DEFINITION_INDEX]) == true &&
           outPlan[DEFINITION_INDEX].Inputs.TryAdd(TEXTURE_INDEX) == true;
}

// The first supplied style of the region that suits the recipe and passes every check; NO_INDEX when there is none.
uint32 FindFittingPart(const HumanHairInputs& inputs,
                       const HairInputs& parsed,
                       const HairSubject& subject,
                       HumanHairRegion region) noexcept
{
    const HairModel& model = parsed.Model;
    const usize regionIndex = static_cast<usize>(region);
    for (uint32 i = 0; i < model.Parts.GetSize(); ++i)
    {
        const HairPart& part = model.Parts[i];
        Input bytes;
        HumanHairReport ignored;
        HairCards cards;
        HairFits fits;
        HairFailure failure;
        if (part.Region == region && i != parsed.Choices.Regions[regionIndex].Part &&
            SuitsHairline(part, model.Hairlines[parsed.Choices.Hairline]) == true &&
            HasConflict(model, parsed.Choices, i) == false &&
            ConnectFile(inputs.Files,
                        part.File,
                        part.Content,
                        MAX_HUMAN_HAIR_PART_BYTES,
                        HumanHairDocument::Part,
                        bytes,
                        ignored) == GenerationStatus::Success &&
            TryReadHairPart(bytes, model, part, cards) == GenerationStatus::Success &&
            TryMeasureHair(cards, subject, model.Limits[regionIndex], nullptr, fits, failure) == true &&
            failure.Issue == HumanHairIssue::None)
        {
            return i;
        }
    }
    return NO_INDEX;
}

void DescribeFailure(const HumanHairInputs& inputs,
                     const HairInputs& parsed,
                     const HairSubject& subject,
                     HumanHairRegion region,
                     const HairFailure& failure,
                     HumanHairReport& outReport) noexcept
{
    DescribeChoice(parsed, region, outReport);
    outReport.Issue = failure.Issue;
    outReport.Document = HumanHairDocument::Part;
    outReport.File = parsed.Model.Parts[parsed.Choices.Regions[static_cast<usize>(region)].Part].File;
    outReport.Card = failure.Card;
    outReport.Row = failure.Row;
    outReport.Camera = static_cast<HumanFaceCamera>(failure.Camera);
    outReport.Value = failure.Value;
    outReport.Limit = failure.Limit;
    if (failure.Pose > 0 && failure.Pose <= parsed.Face.Model.PoseTests.GetSize())
    {
        outReport.Pose = parsed.Face.Model.PoseTests[failure.Pose - 1].Id;
    }
    const uint32 repair = outReport.IsLocked == true ? NO_INDEX : FindFittingPart(inputs, parsed, subject, region);
    if (repair != NO_INDEX)
    {
        outReport.RepairStyle = parsed.Model.Parts[repair].Id;
    }
}

// Fill the measured results and content digests from the ready products.
bool TryReadProducts(const HairInputs& parsed,
                     const Plan& plan,
                     const GenerationCandidate& candidate,
                     HumanHair& inoutHair) noexcept
{
    const auto getParameters = [&plan](usize index) noexcept -> GenerationDigest {
        return ComputeGenerationDigest(View(plan[index].Parameters));
    };
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const GenerationProduct& fit = candidate.Products[FIRST_FIT_INDEX + i];
        const GenerationProduct& check = candidate.Products[FIRST_CHECK_INDEX + i];
        MeshSpan mesh;
        Array<HumanHairCard> cards;
        HairFits fits;
        if (TryReadFit(getParameters(FIRST_FIT_INDEX + i), View(fit.Bytes), mesh, cards) == false ||
            TryReadFits(getParameters(FIRST_CHECK_INDEX + i),
                        ComputeGenerationDigest(View(fit.Bytes)),
                        View(check.Bytes),
                        fits) == false)
        {
            return false;
        }
        HumanHairAssignment& region = inoutHair.Regions[i];
        if (region.IsExcluded == true)
        {
            continue;
        }
        region.CardCount = static_cast<uint32>(cards.GetSize());
        region.VertexCount = mesh.VertexCount;
        region.TriangleCount = mesh.TriangleCount;
        region.Mesh = fit.Output;
        region.Fits = fits.Fits;
        region.FitCount = fits.Count;
        for (usize pose = 1; pose < fits.Count; ++pose)
        {
            region.Fits[pose].Pose = parsed.Face.Model.PoseTests[pose - 1].Id;
        }
    }
    uint32 size = 0;
    Input texels;
    if (TryReadStrands(getParameters(TEXTURE_INDEX), View(candidate.Products[TEXTURE_INDEX].Bytes), size, texels) ==
        false)
    {
        return false;
    }
    inoutHair.Texture = ComputeGenerationDigest(texels);
    inoutHair.Definition = candidate.Products[DEFINITION_INDEX].Output;
    return true;
}

// An accepted product and the parameter digest it starts with. Published products were validated against their stage.
Input GetAcceptedProduct(const GenerationManifest& accepted, usize index, GenerationDigest& outParameters) noexcept
{
    const GenerationProduct* const productOrNull = accepted.FindProduct(HAIR_SCOPE, static_cast<uint32>(index + 1));
    if (accepted.Products.GetSize() != PLAN_STAGES || productOrNull == nullptr)
    {
        return {};
    }
    const Input product = View(productOrNull->Bytes);
    GenerationByteReader reader(product);
    outParameters = reader.ReadDigest();
    return product;
}

// Fit every region to the subject's one expression and check it.
GenerationStatus PoseRegions(const HumanHairInputs& inputs,
                             const HairInputs& parsed,
                             const HairSubject& subject,
                             StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT>& outMeshes,
                             HumanHairReport& outReport) noexcept
{
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HairCards& cards = parsed.Cards[i];
        Array<HairAnchor> anchors;
        HairFits fits;
        HairFailure failure;
        for (const HairCard& card : cards.Cards)
        {
            if (anchors.TryAdd(ResolveHairAnchor(card, subject.Triangles, subject.Poses[0])) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
        }
        if (TryFitHairCards(cards, anchors, outMeshes[i], failure) == false ||
            (failure.Issue == HumanHairIssue::None &&
             TryMeasureHair(cards, subject, parsed.Model.Limits[i], &outMeshes[i], fits, failure) == false))
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanHairIssue::None)
        {
            DescribeFailure(inputs, parsed, subject, static_cast<HumanHairRegion>(i), failure, outReport);
            return GenerationStatus::ConstraintFailed;
        }
    }
    return GenerationStatus::Success;
}
} // namespace

std::string_view GetHumanHairRegionId(HumanHairRegion region) noexcept
{
    const usize index = static_cast<usize>(region);
    return index < HUMAN_HAIR_REGION_COUNT ? REGION_IDS[index] : std::string_view{};
}

std::string_view GetHumanHairSlotName(HumanHairRegion region) noexcept
{
    const usize index = static_cast<usize>(region);
    return index < HUMAN_HAIR_REGION_COUNT ? SLOT_NAMES[index] : std::string_view{};
}

GenerationStatus TryListHumanHairFiles(foundation::BorrowedView<const uint8> library,
                                       foundation::Array<ResourcePath>& outFiles,
                                       HumanHairReport& outReport) noexcept
{
    HumanHairReport report;
    HairModel model;
    GenerationStatus status = TryReadHairLibrary(library, model, report);
    Array<ResourcePath> files;
    bool isAdded = true;
    for (usize i = 0; status == GenerationStatus::Success && i < model.Parts.GetSize(); ++i)
    {
        isAdded = isAdded == true && files.TryAdd(model.Parts[i].File) == true;
    }
    for (usize i = 0; status == GenerationStatus::Success && i < model.Maps.GetSize(); ++i)
    {
        isAdded = isAdded == true && files.TryAdd(model.Maps[i].File) == true;
    }
    if (isAdded == false)
    {
        status = GenerationStatus::OutOfMemory;
    }
    if (status == GenerationStatus::Success)
    {
        outFiles = Move(files);
    }
    outReport = report;
    return status;
}

GenerationStatus TryCookHumanHair(const HumanHairInputs& inputs,
                                  const HumanFace& face,
                                  GenerationCoordinator& inoutCoordinator,
                                  GenerationTrace& inoutTrace,
                                  HumanHair& outHair,
                                  HumanHairReport& outReport) noexcept
{
    HumanHairReport report;
    HairInputs parsed;
    GenerationStatus status = ReadInputs(inputs, face, parsed, report);
    if (status != GenerationStatus::Success)
    {
        outReport = report;
        return status;
    }
    HumanHair hair = ResolveHair(parsed);
    HairSubject subject;
    PlanKernels kernels;
    Plan plan;
    if (TryBuildSubject(parsed, subject) == false || TryBuildPlan(parsed, subject, hair, kernels, plan) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    const BorrowedView<const GenerationStage> stages{plan.GetData(), PLAN_STAGES};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(stages, candidate);
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(stages, inoutTrace, candidate);
    }
    for (usize i = 0; status == GenerationStatus::ConstraintFailed && i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HairFailure& fit = kernels.Fits[i].GetFailure();
        const HairFailure& failure = fit.Issue != HumanHairIssue::None ? fit : kernels.Checks[i].GetFailure();
        if (failure.Issue != HumanHairIssue::None)
        {
            DescribeFailure(inputs, parsed, subject, static_cast<HumanHairRegion>(i), failure, report);
            break;
        }
    }
    if (status == GenerationStatus::Success && TryReadProducts(parsed, plan, candidate, hair) == false)
    {
        status = GenerationStatus::OutOfMemory;
    }
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryPublish(candidate);
    }
    if (status == GenerationStatus::Success)
    {
        outHair = hair;
        report = {};
    }
    else
    {
        inoutCoordinator.Reject(candidate);
    }
    outReport = report;
    return status;
}

bool TryReadHumanHairMesh(const GenerationManifest& accepted, HumanHairRegion region, HumanHairMesh& outMesh) noexcept
{
    const usize index = static_cast<usize>(region);
    GenerationDigest parameters;
    if (index >= HUMAN_HAIR_REGION_COUNT)
    {
        return false;
    }
    const Input product = GetAcceptedProduct(accepted, FIRST_FIT_INDEX + index, parameters);
    HumanHairMesh mesh;
    if (product.IsEmpty() == true || TryDecodeFit(parameters, product, mesh) == false)
    {
        return false;
    }
    outMesh = Move(mesh);
    return true;
}

bool TryReadHumanHairTexture(const GenerationManifest& accepted, HumanHairTexture& outTexture) noexcept
{
    GenerationDigest parameters;
    const Input product = GetAcceptedProduct(accepted, TEXTURE_INDEX, parameters);
    HumanHairTexture texture;
    Input texels;
    if (product.IsEmpty() == true || TryReadStrands(parameters, product, texture.Size, texels) == false ||
        texture.Texels.TryAddRange(texels) == false)
    {
        return false;
    }
    outTexture = Move(texture);
    return true;
}

GenerationStatus TryPoseHumanHair(const HumanHairInputs& inputs,
                                  foundation::BorrowedView<const uint8> pose,
                                  const HumanFace& face,
                                  foundation::StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT>& outMeshes,
                                  HumanHairReport& outReport) noexcept
{
    HumanHairReport report;
    HumanFacePose checked;
    HumanFaceReport& faceReport = report.Appearance.Face;
    GenerationStatus status = TryPoseHumanFace(inputs.Face, pose, face, checked, faceReport);
    if (status != GenerationStatus::Success)
    {
        if (faceReport.Issue != HumanFaceIssue::None)
        {
            report.Appearance.Issue = HumanAppearanceIssue::InvalidFace;
            report.Appearance.Document = HumanAppearanceDocument::Face;
            RejectHair(HumanHairDocument::Appearance, HumanHairIssue::InvalidAppearance, status, report);
        }
        outReport = report;
        return status;
    }
    HairInputs parsed;
    FaceRequest expressions;
    FaceSurface shaped;
    HairSubject subject;
    StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT> meshes;
    status = ReadInputs(inputs, face, parsed, report);
    if (status == GenerationStatus::Success)
    {
        status = TryReadFaceRequest(pose, HumanFaceDocument::Pose, parsed.Face.Model, expressions, faceReport);
    }
    if (status == GenerationStatus::Success)
    {
        const FaceModel& model = parsed.Face.Model;
        const FaceValues values = WithExpressions(model, parsed.Face.Identity, expressions.Values);
        const bool isBuilt = TryEvaluateFace(model, values, shaped) == true &&
                             TryBeginSubject(parsed, subject) == true && TryAddPose(parsed, shaped, subject) == true;
        status = isBuilt == true ? PoseRegions(inputs, parsed, subject, meshes, report) : GenerationStatus::OutOfMemory;
    }
    if (status == GenerationStatus::Success)
    {
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            outMeshes[i] = Move(meshes[i]);
        }
        report = {};
    }
    outReport = report;
    return status;
}
} // namespace ludus::content::procedural
