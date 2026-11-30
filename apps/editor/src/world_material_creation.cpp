#include "internal/world_material_creation.h"

#include "internal/material_inspection.h"
#include "internal/world_material_document.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/resources/scene.h>

#include <initializer_list>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
namespace format = content::scene_format;

constexpr qsizetype RGB_CHANNELS = static_cast<qsizetype>(format::MATERIAL_RGB_CHANNELS);
/// Members of a diffuse created material: model and base colour.
constexpr qsizetype DIFFUSE_MEMBERS = 2;
/// Members of a metallic-roughness created material: model, base colour, metallic and roughness.
constexpr qsizetype METALLIC_ROUGHNESS_MEMBERS = 4;
/// Members of a coated-diffuse created material: model, base colour and the three coat controls.
constexpr qsizetype COATED_DIFFUSE_MEMBERS = 5;
/// Members of a coated-conductor created material: a coated diffuse's, and the conductor's alpha, index and
/// extinction.
constexpr qsizetype COATED_CONDUCTOR_MEMBERS = 8;
/// The conductor fields follow the coat in COATING_FIELDS.
static_assert(sizeof(COATING_FIELDS) / sizeof(CoatingField) ==
              COATED_DIFFUSE_COATING_FIELD_COUNT + COATED_CONDUCTOR_FIELD_COUNT);
/// The conductor fields of a created coated conductor, which share the coating instance's names and bounds.
[[nodiscard]] foundation::BorrowedView<const CoatingField> GetConductorFields() noexcept
{
    return {COATING_FIELDS + COATED_DIFFUSE_COATING_FIELD_COUNT, COATED_CONDUCTOR_FIELD_COUNT};
}
/// Largest reflectance the conductor draft converts; pbrt-v4 clamps it so the extinction stays finite.
constexpr foundation::float64 MAX_DRAFT_CONDUCTOR_REFLECTANCE = 0.9999;
/// Labels of the base colour channels, in channel order.
constexpr foundation::StaticArray<const char*, format::MATERIAL_RGB_CHANNELS> BASE_COLOR_LABELS{
    {"Base colour red", "Base colour green", "Base colour blue"}};

QJsonObject MakeNumberProperty(const char* label, foundation::float64 minimum, foundation::float64 maximum)
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QString::fromUtf8(label)},
            {QStringLiteral("min"), minimum},
            {QStringLiteral("max"), maximum}};
}
QJsonObject MakeBaseColorProperty(foundation::usize channel)
{
    return MakeNumberProperty(BASE_COLOR_LABELS[channel], 0, 1);
}
QJsonObject MakeMetallicProperty()
{
    return MakeNumberProperty("Metallic", 0, 1);
}
QJsonObject MakeRoughnessProperty()
{
    return MakeNumberProperty("Roughness", format::MIN_AUTHORED_ROUGHNESS, 1);
}
QJsonObject MakeCoatingAlphaProperty()
{
    return MakeNumberProperty("Coating GGX alpha",
                              static_cast<foundation::float64>(format::LUDUS_COATING_MIN_ALPHA),
                              1);
}
QJsonObject MakeCoatingEtaProperty()
{
    return MakeNumberProperty("Coating IOR",
                              1,
                              static_cast<foundation::float64>(format::MAX_MATERIAL_OPTICAL_CONSTANT));
}
QJsonObject MakeCoatingThicknessProperty()
{
    return MakeNumberProperty("Coating optical thickness",
                              0,
                              static_cast<foundation::float64>(format::MAX_MATERIAL_OPTICAL_CONSTANT));
}

[[nodiscard]] bool IsNumberInRange(const QJsonObject& property, const QJsonValue& value, QString& outError)
{
    const foundation::float64 number = value.toDouble(-1);
    const foundation::float64 minimum = property.value(QStringLiteral("min")).toDouble();
    const foundation::float64 maximum = property.value(QStringLiteral("max")).toDouble();
    if (value.isDouble() == true && foundation::math::IsFinite(number) == true && number >= minimum &&
        number <= maximum)
    {
        return true;
    }
    outError = QStringLiteral("%1: enter a finite value from %2 to %3.")
                   .arg(property.value(QStringLiteral("label")).toString(),
                        QString::number(minimum),
                        QString::number(maximum));
    return false;
}

foundation::float64 ClampToProperty(const QJsonObject& property, foundation::float64 value)
{
    return foundation::math::Clamp(value,
                                   property.value(QStringLiteral("min")).toDouble(),
                                   property.value(QStringLiteral("max")).toDouble());
}

/// Bytes of one RGBA8 texel of a SceneTexture.
constexpr foundation::usize TEXEL_BYTES = 4;

/// Whether every texel of a texture equals its first: the solid-colour swatch an untextured import cooks. Stops at the
/// first differing texel.
[[nodiscard]] bool IsSolidTexture(const resources::SceneTexture& texture)
{
    const foundation::usize bytes = texture.Pixels.GetSize();
    if (bytes < TEXEL_BYTES)
    {
        return false;
    }
    const foundation::uint8* pixels = texture.Pixels.GetData();
    for (foundation::usize offset = TEXEL_BYTES; offset + TEXEL_BYTES <= bytes; offset += TEXEL_BYTES)
    {
        for (foundation::usize channel = 0; channel < TEXEL_BYTES; ++channel)
        {
            if (pixels[offset + channel] != pixels[channel])
            {
                return false;
            }
        }
    }
    return true;
}

QLabel* MakeCreationLabel(const QString& text, QWidget* parent)
{
    QLabel* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}
} // namespace

bool ValidateCreatedMaterial(const QJsonValue& value, QString& outError)
{
    const QJsonObject definition = value.toObject();
    const QString model = definition.value(QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY)).toString();
    const bool isDiffuse = model == QString::fromLatin1(CREATED_MATERIAL_DIFFUSE);
    const bool isMetallicRoughness = model == QString::fromLatin1(CREATED_MATERIAL_METALLIC_ROUGHNESS);
    const bool isCoatedConductor = model == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR);
    const bool isCoated = model == QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE) || isCoatedConductor;
    const QJsonValue baseColor = definition.value(QString::fromLatin1(CREATED_MATERIAL_BASE_COLOR_KEY));
    const qsizetype expectedMembers = isDiffuse == true             ? DIFFUSE_MEMBERS
                                      : isMetallicRoughness == true ? METALLIC_ROUGHNESS_MEMBERS
                                      : isCoatedConductor == true   ? COATED_CONDUCTOR_MEMBERS
                                                                    : COATED_DIFFUSE_MEMBERS;
    if (value.isObject() == false || (isDiffuse == false && isMetallicRoughness == false && isCoated == false) ||
        definition.size() != expectedMembers || baseColor.isArray() == false ||
        baseColor.toArray().size() != RGB_CHANNELS ||
        (isMetallicRoughness == true &&
         (definition.contains(QString::fromLatin1(CREATED_MATERIAL_METALLIC_KEY)) == false ||
          definition.contains(QString::fromLatin1(CREATED_MATERIAL_ROUGHNESS_KEY)) == false)) ||
        (isCoated == true &&
         (definition.contains(QString::fromLatin1(CREATED_MATERIAL_COATING_ALPHA_KEY)) == false ||
          definition.contains(QString::fromLatin1(CREATED_MATERIAL_COATING_ETA_KEY)) == false ||
          definition.contains(QString::fromLatin1(CREATED_MATERIAL_COATING_THICKNESS_KEY)) == false)))
    {
        outError = QStringLiteral("A created material is diffuse with a red, green and blue base colour, "
                                  "metallic-roughness with a base colour, metallic and roughness, coated-diffuse "
                                  "with a substrate base colour and coat alpha, IOR and thickness, or "
                                  "coated-conductor with that coat and a conductor alpha, RGB IOR and RGB "
                                  "extinction. Create it again from the slot.");
        return false;
    }
    const QJsonArray channels = baseColor.toArray();
    for (foundation::usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        if (IsNumberInRange(MakeBaseColorProperty(channel), channels.at(static_cast<qsizetype>(channel)), outError) ==
            false)
        {
            return false;
        }
    }
    if (isMetallicRoughness == true)
    {
        return IsNumberInRange(MakeMetallicProperty(),
                               definition.value(QString::fromLatin1(CREATED_MATERIAL_METALLIC_KEY)),
                               outError) == true &&
               IsNumberInRange(MakeRoughnessProperty(),
                               definition.value(QString::fromLatin1(CREATED_MATERIAL_ROUGHNESS_KEY)),
                               outError) == true;
    }
    if (isCoated == true &&
        (IsNumberInRange(MakeCoatingAlphaProperty(),
                         definition.value(QString::fromLatin1(CREATED_MATERIAL_COATING_ALPHA_KEY)),
                         outError) == false ||
         IsNumberInRange(MakeCoatingEtaProperty(),
                         definition.value(QString::fromLatin1(CREATED_MATERIAL_COATING_ETA_KEY)),
                         outError) == false ||
         IsNumberInRange(MakeCoatingThicknessProperty(),
                         definition.value(QString::fromLatin1(CREATED_MATERIAL_COATING_THICKNESS_KEY)),
                         outError) == false))
    {
        return false;
    }
    if (isCoatedConductor == true)
    {
        for (const CoatingField& field : GetConductorFields())
        {
            if (IsNumberInRange(field.MakeNumberProperty(), field.Read(definition), outError) == false)
            {
                return false;
            }
        }
    }
    return true;
}

QJsonObject MakeCreatedMaterialDraft(const resources::SceneMaterial& material)
{
    QJsonArray baseColor;
    for (const foundation::float32 channel : {material.Reflectance.X, material.Reflectance.Y, material.Reflectance.Z})
    {
        baseColor.append(ClampToProperty(MakeBaseColorProperty(0), static_cast<foundation::float64>(channel)));
    }
    return {{QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY), QString::fromLatin1(CREATED_MATERIAL_METALLIC_ROUGHNESS)},
            {QString::fromLatin1(CREATED_MATERIAL_BASE_COLOR_KEY), baseColor},
            {QString::fromLatin1(CREATED_MATERIAL_METALLIC_KEY),
             ClampToProperty(MakeMetallicProperty(), static_cast<foundation::float64>(material.Metallic))},
            {QString::fromLatin1(CREATED_MATERIAL_ROUGHNESS_KEY),
             ClampToProperty(MakeRoughnessProperty(), static_cast<foundation::float64>(material.Roughness))}};
}

QJsonObject MakeCoatedDiffuseMaterialDraft(const resources::SceneMaterial& material)
{
    QJsonArray baseColor;
    for (const foundation::float32 channel : {material.Reflectance.X, material.Reflectance.Y, material.Reflectance.Z})
    {
        baseColor.append(ClampToProperty(MakeBaseColorProperty(0), static_cast<foundation::float64>(channel)));
    }
    // An already coated record seeds its own coat; any other model starts from the shared coating defaults.
    const bool isCoated = format::IsCoatedModel(material.Scattering.Model);
    const foundation::float64 alpha = isCoated == true
                                          ? static_cast<foundation::float64>(material.Scattering.AlphaU)
                                          : static_cast<foundation::float64>(format::LUDUS_COATING_MIN_ALPHA);
    const foundation::float64 eta = isCoated == true ? static_cast<foundation::float64>(material.Scattering.CoatingEta)
                                                     : static_cast<foundation::float64>(format::DEFAULT_COATING_ETA);
    const foundation::float64 thickness = isCoated == true
                                              ? static_cast<foundation::float64>(material.Scattering.CoatingThickness)
                                              : static_cast<foundation::float64>(format::DEFAULT_COATING_THICKNESS);
    return {
        {QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY), QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE)},
        {QString::fromLatin1(CREATED_MATERIAL_BASE_COLOR_KEY), baseColor},
        {QString::fromLatin1(CREATED_MATERIAL_COATING_ALPHA_KEY), ClampToProperty(MakeCoatingAlphaProperty(), alpha)},
        {QString::fromLatin1(CREATED_MATERIAL_COATING_ETA_KEY), ClampToProperty(MakeCoatingEtaProperty(), eta)},
        {QString::fromLatin1(CREATED_MATERIAL_COATING_THICKNESS_KEY),
         ClampToProperty(MakeCoatingThicknessProperty(), thickness)}};
}

QJsonObject MakeCoatedConductorMaterialDraft(const resources::SceneMaterial& material)
{
    // The coat starts as a coated diffuse's would: the record's own coat, or the shared coating defaults.
    QJsonObject draft = MakeCoatedDiffuseMaterialDraft(material);
    draft.insert(QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY),
                 QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR));
    const format::MaterialScattering& scattering = material.Scattering;
    format::MaterialScattering conductor = scattering;
    if (scattering.Model != format::MaterialModel::CoatedConductor &&
        format::HasRoughConductorLobe(scattering.Model) == true)
    {
        // A rough conductor keeps its complex index and alpha beneath the coat.
        conductor.AlphaV = scattering.AlphaU;
    }
    else if (scattering.Model != format::MaterialModel::CoatedConductor)
    {
        // Any other record becomes a conductor of its base colour, through pbrt-v4's reflectance parameterization
        // (Matt Pharr, Wenzel Jakob and Greg Humphreys, pbrt-v4 CoatedConductorMaterial::GetBxDF,
        // src/pbrt/materials.cpp): index 1 and extinction 2 sqrt(r) / sqrt(1 - r), whose normal-incidence Fresnel
        // reflectance is r. Its perceptual roughness squared is the conductor's GGX alpha.
        const foundation::StaticArray<foundation::float32, format::MATERIAL_RGB_CHANNELS> reflectance{
            {material.Reflectance.X, material.Reflectance.Y, material.Reflectance.Z}};
        for (foundation::usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
        {
            const foundation::float64 r =
                foundation::math::Clamp(static_cast<foundation::float64>(reflectance[channel]),
                                        0.0,
                                        MAX_DRAFT_CONDUCTOR_REFLECTANCE);
            conductor.Eta[channel] = 1;
            conductor.K[channel] =
                static_cast<foundation::float32>(2 * foundation::math::Sqrt(r) / foundation::math::Sqrt(1 - r));
        }
        const foundation::float64 roughness = static_cast<foundation::float64>(material.Roughness);
        conductor.AlphaV = static_cast<foundation::float32>(roughness * roughness);
    }
    for (const CoatingField& field : GetConductorFields())
    {
        const QJsonObject property = field.MakeNumberProperty();
        field.Write(ClampToProperty(property, static_cast<foundation::float64>(field.Read(conductor))), draft);
    }
    return draft;
}

QStringList DescribeKeptMaterialInputs(const resources::SceneDefinition& scene,
                                       const resources::SceneMaterial& material)
{
    QStringList inputs;
    const bool isSwatch =
        material.Texture < scene.Textures.GetSize() && IsSolidTexture(scene.Textures[material.Texture]) == true;
    if (material.Texture != format::NO_TEXTURE && isSwatch == false)
    {
        inputs.append(QStringLiteral("base colour map"));
    }
    if (material.SurfaceTexture != format::NO_TEXTURE)
    {
        inputs.append(QStringLiteral("normal and surface map"));
    }
    if (material.EmissionTexture != format::NO_TEXTURE)
    {
        inputs.append(QStringLiteral("emission map"));
    }
    if (material.Emission != foundation::math::Vector3{})
    {
        inputs.append(QStringLiteral("emission"));
    }
    if (material.IsAlphaMasked == true)
    {
        inputs.append(QStringLiteral("alpha mask"));
    }
    return inputs;
}

WorldMaterialCreationDialog::WorldMaterialCreationDialog(const MaterialCreationRequest& request, QWidget* parentOrNull)
    : QDialog(parentOrNull), mModel(new QComboBox(this)), mMetallic(new QLineEdit(this)),
      mRoughness(new QLineEdit(this)), mCoatingAlpha(new QLineEdit(this)), mCoatingEta(new QLineEdit(this)),
      mCoatingThickness(new QLineEdit(this)), mError(MakeCreationLabel(QString(), this)),
      mApply(new QPushButton(request.IsEditing == true ? QStringLiteral("Apply changes")
                                                       : QStringLiteral("Create and apply"),
                             this))
{
    setObjectName(QStringLiteral("worldMaterialCreation"));
    setWindowTitle(request.IsEditing == true ? QStringLiteral("Edit created material")
                                             : QStringLiteral("Create material from import"));
    setModal(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    const QString source = request.SourceName.isEmpty() == true
                               ? request.SourceId
                               : QStringLiteral("%1 · %2").arg(request.SourceName, request.SourceId);
    const QString draftModel = request.Draft.value(QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY)).toString();
    const bool isDiffuseDraft = draftModel == QString::fromLatin1(CREATED_MATERIAL_DIFFUSE);
    const bool isCoatedDraft = draftModel == QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE);
    const bool isPaintDraft = draftModel == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR);
    const QString summary =
        isPaintDraft == true
            ? QStringLiteral("Material: %1\nCreate metallic paint: an ordered dielectric coat over a rough conductor. "
                             "The base colour is the raster approximation's metal colour. The created material "
                             "replaces it for %2 World slots and for future imports of this source material. Edit "
                             "the coat and conductor parameters in the Material document.")
        : isCoatedDraft == true
            ? QStringLiteral("Material: %1\nCreate an ordered dielectric coat over a diffuse substrate (its base "
                             "colour). The created material replaces it for %2 World slots and for future imports of "
                             "this source material. Edit the coat parameters in the Material document.")
        : isDiffuseDraft == true
            ? QStringLiteral("Material: %1\nUse Diffuse scattering and the base colour below for %2 World slots "
                             "and future imports of this material. Diffuse removes the specular reflection. "
                             "The source asset remains available and Undo restores the previous material.")
            : QStringLiteral("Imported material: %1\nIts source model has no Ludus shading implementation. The created "
                             "material replaces it for %2 World slots and for future imports of this source material. "
                             "The source file keeps its unsupported inputs for reimport.");
    QLabel* identity = MakeCreationLabel(summary.arg(source).arg(request.AffectedSlots.size()), this);
    identity->setObjectName(QStringLiteral("worldMaterialCreationSource"));
    layout->addWidget(identity);
    QLabel* affected = MakeCreationLabel(request.AffectedSlots.join(QLatin1Char('\n')), this);
    affected->setObjectName(QStringLiteral("worldMaterialCreationSlots"));
    layout->addWidget(affected);
    QLabel* kept = MakeCreationLabel(
        request.KeptInputs.isEmpty() == true
            ? QStringLiteral("The import kept no maps or emission for this material.")
            : QStringLiteral("Kept from the import: %1.").arg(request.KeptInputs.join(QStringLiteral(", "))),
        this);
    kept->setObjectName(QStringLiteral("worldMaterialCreationKept"));
    layout->addWidget(kept);

    QFormLayout* fields = new QFormLayout;
    mModel->setObjectName(QStringLiteral("worldMaterialCreationModel"));
    mModel->setAccessibleName(QStringLiteral("Created material model"));
    mModel->addItem(QStringLiteral("Metallic-roughness"), QString::fromLatin1(CREATED_MATERIAL_METALLIC_ROUGHNESS));
    mModel->addItem(QStringLiteral("Diffuse"), QString::fromLatin1(CREATED_MATERIAL_DIFFUSE));
    mModel->addItem(QStringLiteral("Coated diffuse (varnish over substrate)"),
                    QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE));
    mModel->addItem(QStringLiteral("Coated conductor (metallic paint)"),
                    QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR));
    const QString model = request.Draft.value(QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY)).toString();
    const foundation::int32 modelIndex = mModel->findData(model);
    mModel->setCurrentIndex(modelIndex < 0 ? 0 : modelIndex);
    fields->addRow(QStringLiteral("Model"), mModel);
    const QJsonArray baseColor = request.Draft.value(QString::fromLatin1(CREATED_MATERIAL_BASE_COLOR_KEY)).toArray();
    for (foundation::usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        QLineEdit* input = new QLineEdit(this);
        input->setObjectName(QStringLiteral("worldMaterialCreationBaseColor%1").arg(channel));
        input->setAccessibleName(QString::fromUtf8(BASE_COLOR_LABELS[channel]));
        SetCoatingInput(*input, baseColor.at(static_cast<qsizetype>(channel)));
        fields->addRow(QString::fromUtf8(BASE_COLOR_LABELS[channel]), input);
        mBaseColor[channel] = input;
    }
    // A diffuse draft has no metallic or roughness; offer the imported ones if the author switches models.
    const auto readNumber = [&request](const char* key, const QJsonObject& property, foundation::float64 fallback) {
        const QJsonValue value = request.Draft.value(QString::fromLatin1(key));
        return QJsonValue(value.isDouble() == true ? value.toDouble() : ClampToProperty(property, fallback));
    };
    mMetallic->setObjectName(QStringLiteral("worldMaterialCreationMetallic"));
    mMetallic->setAccessibleName(QStringLiteral("Metallic"));
    SetCoatingInput(*mMetallic, readNumber(CREATED_MATERIAL_METALLIC_KEY, MakeMetallicProperty(), 0));
    fields->addRow(QStringLiteral("Metallic"), mMetallic);
    mRoughness->setObjectName(QStringLiteral("worldMaterialCreationRoughness"));
    mRoughness->setAccessibleName(QStringLiteral("Roughness"));
    SetCoatingInput(*mRoughness, readNumber(CREATED_MATERIAL_ROUGHNESS_KEY, MakeRoughnessProperty(), 1));
    fields->addRow(QStringLiteral("Roughness"), mRoughness);
    // A coated-diffuse draft layers an ordered dielectric coat over the substrate base colour. The coat controls
    // start from the shared coating defaults; a slot or shared coating instance overrides them after creation.
    mCoatingAlpha->setObjectName(QStringLiteral("worldMaterialCreationCoatingAlpha"));
    mCoatingAlpha->setAccessibleName(QStringLiteral("Coating GGX alpha"));
    SetCoatingInput(*mCoatingAlpha,
                    readNumber(CREATED_MATERIAL_COATING_ALPHA_KEY,
                               MakeCoatingAlphaProperty(),
                               static_cast<foundation::float64>(format::LUDUS_COATING_MIN_ALPHA)));
    fields->addRow(QStringLiteral("Coating GGX alpha"), mCoatingAlpha);
    mCoatingEta->setObjectName(QStringLiteral("worldMaterialCreationCoatingEta"));
    mCoatingEta->setAccessibleName(QStringLiteral("Coating IOR"));
    SetCoatingInput(*mCoatingEta,
                    readNumber(CREATED_MATERIAL_COATING_ETA_KEY,
                               MakeCoatingEtaProperty(),
                               static_cast<foundation::float64>(format::DEFAULT_COATING_ETA)));
    fields->addRow(QStringLiteral("Coating IOR"), mCoatingEta);
    mCoatingThickness->setObjectName(QStringLiteral("worldMaterialCreationCoatingThickness"));
    mCoatingThickness->setAccessibleName(QStringLiteral("Coating optical thickness"));
    SetCoatingInput(*mCoatingThickness,
                    readNumber(CREATED_MATERIAL_COATING_THICKNESS_KEY,
                               MakeCoatingThicknessProperty(),
                               static_cast<foundation::float64>(format::DEFAULT_COATING_THICKNESS)));
    fields->addRow(QStringLiteral("Coating optical thickness"), mCoatingThickness);
    // A coated-conductor draft adds the conductor beneath the coat. Other drafts start these fields from the
    // scattering record's defaults, in case the author switches models.
    const QJsonObject conductorDraft =
        draftModel == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR) ? request.Draft : QJsonObject();
    foundation::usize conductorIndex = 0;
    for (const CoatingField& field : GetConductorFields())
    {
        QLineEdit* input = new QLineEdit(this);
        input->setObjectName(QStringLiteral("worldMaterialCreationConductor:") + field.GetName());
        input->setAccessibleName(QString::fromUtf8(field.Label));
        const QJsonValue drafted = field.Read(conductorDraft);
        const foundation::float64 fallback = static_cast<foundation::float64>(field.Read(format::MaterialScattering{}));
        SetCoatingInput(*input,
                        drafted.isDouble() == true ? drafted
                                                   : QJsonValue(ClampToProperty(field.MakeNumberProperty(), fallback)));
        fields->addRow(QString::fromUtf8(field.Label), input);
        mConductor[conductorIndex] = input;
        ++conductorIndex;
    }
    layout->addLayout(fields);

    mError->setObjectName(QStringLiteral("worldMaterialCreationError"));
    mError->hide();
    layout->addWidget(mError);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    buttons->addButton(mApply, QDialogButtonBox::AcceptRole);
    mApply->setObjectName(QStringLiteral("worldConfirmMaterialCreation"));
    mApply->setAutoDefault(false);
    QPushButton* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setDefault(true);
    cancel->setFocus();
    layout->addWidget(buttons);
    connect(mApply, &QPushButton::clicked, this, &WorldMaterialCreationDialog::requestCreation);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mModel, &QComboBox::currentIndexChanged, this, &WorldMaterialCreationDialog::updateModel);
    updateModel();
}

void WorldMaterialCreationDialog::ShowError(const QString& message)
{
    mError->setText(message);
    mError->setVisible(message.isEmpty() == false);
}

void WorldMaterialCreationDialog::updateModel()
{
    const QString model = mModel->currentData().toString();
    const bool isMetallicRoughness = model == QString::fromLatin1(CREATED_MATERIAL_METALLIC_ROUGHNESS);
    const bool isCoatedConductor = model == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR);
    const bool isCoated = model == QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE) || isCoatedConductor == true;
    mMetallic->setEnabled(isMetallicRoughness);
    mRoughness->setEnabled(isMetallicRoughness);
    mCoatingAlpha->setEnabled(isCoated);
    mCoatingEta->setEnabled(isCoated);
    mCoatingThickness->setEnabled(isCoated);
    for (QLineEdit* input : mConductor)
    {
        input->setEnabled(isCoatedConductor);
    }
}

void WorldMaterialCreationDialog::requestCreation()
{
    const QString model = mModel->currentData().toString();
    QJsonObject definition{{QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY), model}};
    QJsonArray baseColor;
    QString error;
    bool hasChanged = false;
    for (foundation::usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        QJsonValue value;
        if (ReadMaterialNumberInput(MakeBaseColorProperty(channel), *mBaseColor[channel], value, hasChanged, error) ==
            false)
        {
            ShowError(error);
            return;
        }
        baseColor.append(value);
    }
    definition.insert(QString::fromLatin1(CREATED_MATERIAL_BASE_COLOR_KEY), baseColor);
    if (model == QString::fromLatin1(CREATED_MATERIAL_METALLIC_ROUGHNESS))
    {
        QJsonValue metallic;
        QJsonValue roughness;
        if (ReadMaterialNumberInput(MakeMetallicProperty(), *mMetallic, metallic, hasChanged, error) == false ||
            ReadMaterialNumberInput(MakeRoughnessProperty(), *mRoughness, roughness, hasChanged, error) == false)
        {
            ShowError(error);
            return;
        }
        definition.insert(QString::fromLatin1(CREATED_MATERIAL_METALLIC_KEY), metallic);
        definition.insert(QString::fromLatin1(CREATED_MATERIAL_ROUGHNESS_KEY), roughness);
    }
    else if (model == QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE) ||
             model == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR))
    {
        QJsonValue alpha;
        QJsonValue eta;
        QJsonValue thickness;
        if (ReadMaterialNumberInput(MakeCoatingAlphaProperty(), *mCoatingAlpha, alpha, hasChanged, error) == false ||
            ReadMaterialNumberInput(MakeCoatingEtaProperty(), *mCoatingEta, eta, hasChanged, error) == false ||
            ReadMaterialNumberInput(MakeCoatingThicknessProperty(), *mCoatingThickness, thickness, hasChanged, error) ==
                false)
        {
            ShowError(error);
            return;
        }
        definition.insert(QString::fromLatin1(CREATED_MATERIAL_COATING_ALPHA_KEY), alpha);
        definition.insert(QString::fromLatin1(CREATED_MATERIAL_COATING_ETA_KEY), eta);
        definition.insert(QString::fromLatin1(CREATED_MATERIAL_COATING_THICKNESS_KEY), thickness);
    }
    if (model == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR))
    {
        foundation::usize conductorIndex = 0;
        for (const CoatingField& field : GetConductorFields())
        {
            QJsonValue value;
            if (ReadMaterialNumberInput(field.MakeNumberProperty(),
                                        *mConductor[conductorIndex],
                                        value,
                                        hasChanged,
                                        error) == false)
            {
                ShowError(error);
                mConductor[conductorIndex]->setFocus();
                return;
            }
            field.Write(value, definition);
            ++conductorIndex;
        }
    }
    if (ValidateCreatedMaterial(definition, error) == false)
    {
        ShowError(error);
        return;
    }
    ShowError(QString());
    Q_EMIT CreationRequested(definition);
}
} // namespace ludus::editor
