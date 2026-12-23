// The visibility-origin advisory over the checked LUSL syntax tree
// (docs/architecture/shading-language.md#visibility-origin-warning).
//
// An engine `TestVisibility` overload with an explicit `float32x3 originWorld` starts its shadow ray
// exactly at that point. When the point is the `PositionWorld` member of a surface hit the engine
// produced, the ray can hit that surface's own triangle; the `receiver` overload offsets the origin
// by the hit's error bound through `SpawnSurfaceRay`. The pass proves only the argument's origin: it
// cannot predict a runtime intersection, so the finding is a warning in every style setting.
//
// The engine declarations are trusted only from a header that Preprocess recognized by exact
// content (SdkHeader::SceneShader). Within each function body a must-analysis tracks which
// `SurfaceHit` locals and parameters still hold an intact engine hit: seeded by engine producers
// and by the surface-hit parameter of an uncalled closest-hit callback, propagated through whole
// copies, and killed by any other write, any writable argument and any loop or switch that writes
// them. Branch states join by intersection, like the definite-assignment analysis in
// flow_analysis.cpp, so a hit counts as intact only when every path agrees. Work is one walk of each
// body, plus one scan of each loop or switch for the hits it writes.

#include "internal/analysis.hpp"
#include "internal/visibility_receiver_fix.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
namespace
{
using foundation::Array;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// TrackedOfSymbol value of a symbol the analysis does not track.
constexpr uint32 UNTRACKED = 0xffffffffU;
/// Bits per word of a hit state.
constexpr usize BITS_PER_WORD = 64;
/// Most `SurfaceHit` locals and parameters tracked in one function; later ones stay untracked, so
/// reads of them are never reported.
constexpr usize MAX_TRACKED_HITS = 256;
/// Words of a hit state.
constexpr usize STATE_WORDS = MAX_TRACKED_HITS / BITS_PER_WORD;
/// Most `surface-visibility-origin` warnings one translation unit retains; later findings are
/// counted as dropped.
constexpr usize MAX_RETAINED_WARNINGS = 64;
/// Diagnostic slots the pass leaves free, so errors of later stages (lowering) stay visible.
constexpr usize RESERVED_DIAGNOSTICS = 64;
/// Most engine `TestVisibility` overloads with an explicit origin, and most engine hit producers.
constexpr usize MAX_ENGINE_FUNCTIONS = 16;
/// Parameters of a closest-hit callback: scene, hit, queries and payload.
constexpr uint32 CALLBACK_PARAMETER_COUNT = 4;
/// Parameters of the explicit-origin `TestVisibility` overloads: scene, queries, origin and light.
constexpr uint32 VISIBILITY_PARAMETER_COUNT = 4;
/// Components of a world-space position.
constexpr uint8 POSITION_COMPONENTS = 3;

static_assert(MAX_TRACKED_HITS % BITS_PER_WORD == 0);

/// Which tracked hits are intact on every path reaching a point.
struct HitState final
{
    foundation::StaticArray<uint64, STATE_WORDS> Words{};
    bool IsReachable = true;
};

/// An engine function and the parameter position it reads or writes a hit through.
struct EngineFunction final
{
    uint32 Function = NO_SYMBOL;
    /// The `originWorld` position of a TestVisibility overload, or the `out SurfaceHit` position of
    /// a producer; NO_SYMBOL for a producer that returns the hit.
    uint32 Position = NO_SYMBOL;
};

/// Engine declarations of the recognized scene header.
struct SceneDeclarations final
{
    uint32 SurfaceHit = NO_SYMBOL;
    uint32 SurfaceHitType = NO_TYPE;
    uint32 PositionWorld = NO_SYMBOL;
    uint32 SceneContextType = NO_TYPE;
    uint32 RayQueryContextType = NO_TYPE;
    uint32 LightSampleType = NO_TYPE;
    uint32 IncidentLightSampleType = NO_TYPE;
    foundation::StaticArray<EngineFunction, MAX_ENGINE_FUNCTIONS> OriginOverloads{};
    usize OriginOverloadCount = 0;
    /// The TestVisibility overloads that take the hit itself, at the same position.
    foundation::StaticArray<EngineFunction, MAX_ENGINE_FUNCTIONS> ReceiverOverloads{};
    usize ReceiverOverloadCount = 0;
    foundation::StaticArray<EngineFunction, MAX_ENGINE_FUNCTIONS> Producers{};
    usize ProducerCount = 0;
};

/// Engine operations whose `out SurfaceHit` parameter receives a hit the engine produced.
constexpr usize OUT_PRODUCER_COUNT = 5;
constexpr foundation::StaticArray<std::string_view, OUT_PRODUCER_COUNT> OUT_PRODUCERS{
    "TraceClosest",
    "TraceClosestExcludingTriangles",
    "LoadVisibilitySurface",
    "LoadPrimaryHitSurface",
    "TryGetSurfaceHit",
};
/// The engine operation that returns a hit it reconstructed.
constexpr std::string_view VALUE_PRODUCER = "GetSurfaceHit";

// The analyzer passes syntax-node, token and symbol indices, separate uint32 index spaces whose
// parameter names say which is which.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
class VisibilityOriginAnalyzer final
{
public:
    VisibilityOriginAnalyzer(const AnalysisInputs& inputs, DiagnosticSink& inoutSink) noexcept
        : mInputs(inputs), mSink(inoutSink)
    {
    }

    [[nodiscard]] bool Run() noexcept
    {
        if (findDeclarations() == false)
        {
            return true;
        }
        const SemanticModel& model = mInputs.Model;
        if (mTrackedOfSymbol.TryResize(model.Symbols.GetSize(), UNTRACKED) == false ||
            CollectFunctionBodies(mInputs.Tree, model, mBodies) == false ||
            MakeSpecializedModels(model, mSpecializedModels) == false || collectCallbacks() == false)
        {
            return false;
        }
        for (const FunctionBody& body : mBodies)
        {
            mModelOrNull = body.Specialization == NO_SPECIALIZATION ? &model : &mSpecializedModels[body.Specialization];
            analyzeFunction(body);
            if (mIsOutOfMemory == true)
            {
                return false;
            }
        }
        return true;
    }

private:
    // ----- Tree and model access -----------------------------------------------------------------

    [[nodiscard]] const SyntaxNode& getNode(uint32 node) const noexcept
    {
        return mInputs.Tree.Nodes[node];
    }

    [[nodiscard]] uint32 firstChild(uint32 node) const noexcept
    {
        return node == NO_NODE ? NO_NODE : mInputs.Tree.Nodes[node].FirstChild;
    }

    [[nodiscard]] uint32 nextSibling(uint32 node) const noexcept
    {
        return node == NO_NODE ? NO_NODE : mInputs.Tree.Nodes[node].NextSibling;
    }

    [[nodiscard]] SyntaxKind getKind(uint32 node) const noexcept
    {
        return node == NO_NODE ? SyntaxKind::Error : mInputs.Tree.Nodes[node].Kind;
    }

    [[nodiscard]] uint32 skipAttributes(uint32 child) const noexcept
    {
        while (child != NO_NODE && getKind(child) == SyntaxKind::Attribute)
        {
            child = nextSibling(child);
        }
        return child;
    }

    [[nodiscard]] std::string_view spell(uint32 token) const noexcept
    {
        if (token == NO_TOKEN || token >= mInputs.Preprocessed.Tokens.GetSize())
        {
            return {};
        }
        return GetTokenSpelling(mInputs.Request, mInputs.Preprocessed, mInputs.Preprocessed.Tokens[token]);
    }

    [[nodiscard]] const SemanticModel& getModel() const noexcept
    {
        return *mModelOrNull;
    }

    [[nodiscard]] uint32 getSymbol(uint32 node) const noexcept
    {
        return node == NO_NODE ? NO_SYMBOL : getModel().NodeSymbols[node];
    }

    /// `node` without enclosing parentheses.
    [[nodiscard]] uint32 stripParentheses(uint32 node) const noexcept
    {
        while (getKind(node) == SyntaxKind::ParenthesizedExpression)
        {
            node = firstChild(node);
        }
        return node;
    }

    // ----- Engine declarations -------------------------------------------------------------------

    /// True when `symbol` is declared in an `extern slang` block spelled in a recognized scene header.
    [[nodiscard]] bool isEngineSymbol(uint32 symbol) const noexcept
    {
        const SemanticModel& model = mInputs.Model;
        if (symbol >= model.Symbols.GetSize() || model.Symbols[symbol].IsExtern == false)
        {
            return false;
        }
        const uint32 token = model.Symbols[symbol].NameToken;
        if (token == NO_TOKEN || token >= mInputs.Preprocessed.Tokens.GetSize())
        {
            return false;
        }
        const Token& spelled = mInputs.Preprocessed.Tokens[token];
        const foundation::uint16 file = spelled.Location.FileIndex;
        return spelled.IsSynthesized == false && spelled.ExpansionIndex == NO_EXPANSION &&
               file < mInputs.Preprocessed.SdkHeaders.GetSize() &&
               mInputs.Preprocessed.SdkHeaders[file] == SdkHeader::SceneShader;
    }

    [[nodiscard]] bool hasSceneHeader() const noexcept
    {
        for (const SdkHeader header : mInputs.Preprocessed.SdkHeaders)
        {
            if (header == SdkHeader::SceneShader)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] uint32 getParameter(uint32 function, uint32 position) const noexcept
    {
        const Symbol& declared = mInputs.Model.Symbols[function];
        return position < declared.MemberCount ? mInputs.Model.Members[declared.FirstMember + position] : NO_SYMBOL;
    }

    [[nodiscard]] bool isReadOnly(uint32 parameter) const noexcept
    {
        const ParameterDirection direction = mInputs.Model.Symbols[parameter].Direction;
        return direction == ParameterDirection::Unmarked || direction == ParameterDirection::In;
    }

    [[nodiscard]] bool isPositionType(uint32 type) const noexcept
    {
        if (type >= mInputs.Model.Types.GetSize())
        {
            return false;
        }
        const SemanticType& shape = mInputs.Model.Types[type];
        return shape.Kind == TypeKind::Vector && shape.Scalar == ScalarKind::Float32 &&
               shape.Rows == POSITION_COMPONENTS;
    }

    /// Find the engine structs, the `PositionWorld` field, the explicit-origin `TestVisibility`
    /// overloads and the hit producers. False when the translation unit has none to check.
    [[nodiscard]] bool findDeclarations() noexcept
    {
        if (hasSceneHeader() == false)
        {
            return false;
        }
        const SemanticModel& model = mInputs.Model;
        for (uint32 symbol = 0; symbol < model.Symbols.GetSize(); ++symbol)
        {
            if (model.Symbols[symbol].Kind != SymbolKind::Struct || isEngineSymbol(symbol) == false)
            {
                continue;
            }
            const std::string_view name = spell(model.Symbols[symbol].NameToken);
            const uint32 type = model.Symbols[symbol].Type;
            if (name == "SurfaceHit")
            {
                mScene.SurfaceHit = symbol;
                mScene.SurfaceHitType = type;
            }
            else if (name == "SceneContext")
            {
                mScene.SceneContextType = type;
            }
            else if (name == "RayQueryContext")
            {
                mScene.RayQueryContextType = type;
            }
            else if (name == "LightSample")
            {
                mScene.LightSampleType = type;
            }
            else if (name == "IncidentLightSample")
            {
                mScene.IncidentLightSampleType = type;
            }
        }
        if (mScene.SurfaceHit == NO_SYMBOL || mScene.SurfaceHitType == NO_TYPE)
        {
            return false;
        }
        const Symbol& hit = model.Symbols[mScene.SurfaceHit];
        for (uint32 i = 0; i < hit.MemberCount; ++i)
        {
            const uint32 member = model.Members[hit.FirstMember + i];
            if (model.Symbols[member].Kind == SymbolKind::Field &&
                spell(model.Symbols[member].NameToken) == "PositionWorld")
            {
                mScene.PositionWorld = member;
            }
        }
        for (uint32 symbol = 0; symbol < model.Symbols.GetSize(); ++symbol)
        {
            if (model.Symbols[symbol].Kind == SymbolKind::Function && isEngineSymbol(symbol) == true)
            {
                classifyFunction(symbol);
            }
        }
        return mScene.PositionWorld != NO_SYMBOL && mScene.OriginOverloadCount != 0;
    }

    void classifyFunction(uint32 function) noexcept
    {
        const SemanticModel& model = mInputs.Model;
        const Symbol& declared = model.Symbols[function];
        const std::string_view name = spell(declared.NameToken);
        if (name == "TestVisibility")
        {
            const uint32 scene = getParameter(function, 0);
            const uint32 queries = getParameter(function, 1);
            const uint32 origin = getParameter(function, 2);
            const uint32 light = getParameter(function, VISIBILITY_PARAMETER_COUNT - 1);
            const bool isVisibilityOverload = declared.MemberCount == VISIBILITY_PARAMETER_COUNT &&
                                              model.Symbols[scene].Type == mScene.SceneContextType &&
                                              model.Symbols[queries].Type == mScene.RayQueryContextType &&
                                              model.Symbols[queries].Direction == ParameterDirection::Inout &&
                                              isReadOnly(origin) == true && isReadOnly(light) == true &&
                                              (model.Symbols[light].Type == mScene.IncidentLightSampleType ||
                                               model.Symbols[light].Type == mScene.LightSampleType);
            if (isVisibilityOverload == false)
            {
                return;
            }
            const std::string_view originName = spell(model.Symbols[origin].NameToken);
            if (isPositionType(model.Symbols[origin].Type) == true && originName == "originWorld" &&
                mScene.OriginOverloadCount < MAX_ENGINE_FUNCTIONS)
            {
                mScene.OriginOverloads[mScene.OriginOverloadCount] = EngineFunction{function, 2};
                ++mScene.OriginOverloadCount;
            }
            else if (isHitType(model.Symbols[origin].Type) == true && originName == RECEIVER_PARAMETER &&
                     mScene.ReceiverOverloadCount < MAX_ENGINE_FUNCTIONS)
            {
                mScene.ReceiverOverloads[mScene.ReceiverOverloadCount] = EngineFunction{function, 2};
                ++mScene.ReceiverOverloadCount;
            }
            return;
        }
        if (name == VALUE_PRODUCER && declared.Type == mScene.SurfaceHitType)
        {
            addProducer(EngineFunction{function, NO_SYMBOL});
            return;
        }
        for (const std::string_view producer : OUT_PRODUCERS)
        {
            if (name != producer)
            {
                continue;
            }
            uint32 position = NO_SYMBOL;
            for (uint32 i = 0; i < declared.MemberCount; ++i)
            {
                const uint32 parameter = getParameter(function, i);
                if (model.Symbols[parameter].Direction == ParameterDirection::Out &&
                    model.Symbols[parameter].Type == mScene.SurfaceHitType)
                {
                    position = position == NO_SYMBOL ? i : UNTRACKED;
                }
            }
            if (position != NO_SYMBOL && position != UNTRACKED)
            {
                addProducer(EngineFunction{function, position});
            }
            return;
        }
    }

    void addProducer(const EngineFunction& producer) noexcept
    {
        if (mScene.ProducerCount < MAX_ENGINE_FUNCTIONS)
        {
            mScene.Producers[mScene.ProducerCount] = producer;
            ++mScene.ProducerCount;
        }
    }

    [[nodiscard]] uint32 findOriginPosition(uint32 function) const noexcept
    {
        for (usize i = 0; i < mScene.OriginOverloadCount; ++i)
        {
            if (mScene.OriginOverloads[i].Function == function)
            {
                return mScene.OriginOverloads[i].Position;
            }
        }
        return NO_SYMBOL;
    }

    /// The overload that takes a surface hit and the light type of the explicit-origin overload
    /// `function`, or NO_SYMBOL.
    [[nodiscard]] uint32 findReceiverOverload(uint32 function) const noexcept
    {
        const Array<Symbol>& symbols = mInputs.Model.Symbols;
        const uint32 lightType = symbols[getParameter(function, VISIBILITY_PARAMETER_COUNT - 1)].Type;
        for (usize i = 0; i < mScene.ReceiverOverloadCount; ++i)
        {
            const uint32 receiver = mScene.ReceiverOverloads[i].Function;
            if (symbols[getParameter(receiver, VISIBILITY_PARAMETER_COUNT - 1)].Type == lightType)
            {
                return receiver;
            }
        }
        return NO_SYMBOL;
    }

    /// The producer entry of `function`, or nullptr.
    [[nodiscard]] const EngineFunction* findProducerOrNull(uint32 function) const noexcept
    {
        for (usize i = 0; i < mScene.ProducerCount; ++i)
        {
            if (mScene.Producers[i].Function == function)
            {
                return &mScene.Producers[i];
            }
        }
        return nullptr;
    }

    // ----- Closest-hit callbacks -----------------------------------------------------------------

    /// True when `function` has the closest-hit callback contract of the shared scene interface:
    /// `void F(SceneContext scene, SurfaceHit hit, inout RayQueryContext queries, inout Payload
    /// payload)`, with the engine types. The renderer passes such a callback the hit of its own
    /// TraceClosest.
    [[nodiscard]] bool hasCallbackContract(uint32 function) const noexcept
    {
        const SemanticModel& model = mInputs.Model;
        const Symbol& declared = model.Symbols[function];
        if (declared.Kind != SymbolKind::Function || declared.IsExtern == true || declared.IsDefined == false ||
            declared.Parent != NO_SYMBOL || declared.TypeParameterCount != 0 ||
            declared.MemberCount != CALLBACK_PARAMETER_COUNT || declared.Type >= model.Types.GetSize() ||
            model.Types[declared.Type].Kind != TypeKind::Void)
        {
            return false;
        }
        const uint32 scene = getParameter(function, 0);
        const uint32 hit = getParameter(function, 1);
        const uint32 queries = getParameter(function, 2);
        const uint32 payload = getParameter(function, CALLBACK_PARAMETER_COUNT - 1);
        const uint32 payloadType = model.Symbols[payload].Type;
        return model.Symbols[scene].Type == mScene.SceneContextType && isReadOnly(scene) == true &&
               model.Symbols[hit].Type == mScene.SurfaceHitType && isReadOnly(hit) == true &&
               model.Symbols[queries].Type == mScene.RayQueryContextType &&
               model.Symbols[queries].Direction == ParameterDirection::Inout &&
               model.Symbols[payload].Direction == ParameterDirection::Inout && payloadType < model.Types.GetSize() &&
               model.Types[payloadType].Kind == TypeKind::Struct;
    }

    /// Collect the functions with the callback contract that no code of the translation unit calls:
    /// only the renderer can run them, as the linked closest-hit callback.
    [[nodiscard]] bool collectCallbacks() noexcept
    {
        const SemanticModel& model = mInputs.Model;
        if (mScene.SceneContextType == NO_TYPE || mScene.RayQueryContextType == NO_TYPE)
        {
            return true;
        }
        for (uint32 symbol = 0; symbol < model.Symbols.GetSize(); ++symbol)
        {
            if (hasCallbackContract(symbol) == true && mCallbacks.TryAdd(symbol) == false)
            {
                return false;
            }
        }
        if (mCallbacks.IsEmpty() == true)
        {
            return true;
        }
        const auto removeCalled = [this](uint32 called) noexcept { // ludus-style: inferred-type: lambda closure
            for (usize i = 0; i < mCallbacks.GetSize(); ++i)
            {
                if (mCallbacks[i] == called)
                {
                    mCallbacks[i] = NO_SYMBOL;
                }
            }
        };
        for (usize node = 0; node < model.NodeCallKinds.GetSize(); ++node)
        {
            if (model.NodeCallKinds[node] == CallKind::Function)
            {
                removeCalled(model.NodeSymbols[node]);
            }
        }
        for (usize fact = 0; fact < model.SpecializedNodeCallKinds.GetSize(); ++fact)
        {
            if (model.SpecializedNodeCallKinds[fact] == CallKind::Function)
            {
                removeCalled(model.SpecializedNodeSymbols[fact]);
            }
        }
        return true;
    }

    [[nodiscard]] bool isCallback(uint32 function) const noexcept
    {
        for (const uint32 callback : mCallbacks)
        {
            if (callback == function && function != NO_SYMBOL)
            {
                return true;
            }
        }
        return false;
    }

    // ----- States --------------------------------------------------------------------------------

    [[nodiscard]] uint32 getTracked(uint32 symbol) const noexcept
    {
        return symbol == NO_SYMBOL || symbol >= mTrackedOfSymbol.GetSize() ? UNTRACKED : mTrackedOfSymbol[symbol];
    }

    [[nodiscard]] static bool isIntact(const HitState& state, uint32 tracked) noexcept
    {
        return tracked != UNTRACKED &&
               (state.Words[tracked / BITS_PER_WORD] & (uint64{1} << (tracked % BITS_PER_WORD))) != 0;
    }

    static void setIntact(HitState& inoutState, uint32 tracked, bool isIntactNow) noexcept
    {
        if (tracked == UNTRACKED)
        {
            return;
        }
        const uint64 bit = uint64{1} << (tracked % BITS_PER_WORD);
        if (isIntactNow == true)
        {
            inoutState.Words[tracked / BITS_PER_WORD] |= bit;
        }
        else
        {
            inoutState.Words[tracked / BITS_PER_WORD] &= ~bit;
        }
    }

    /// `inoutState` becomes the state of a point reached from it or from `other`.
    static void joinState(HitState& inoutState, const HitState& other) noexcept
    {
        if (other.IsReachable == false)
        {
            return;
        }
        if (inoutState.IsReachable == false)
        {
            inoutState = other;
            return;
        }
        for (usize i = 0; i < STATE_WORDS; ++i)
        {
            inoutState.Words[i] &= other.Words[i];
        }
    }

    /// Clear the hits in `written` from `inoutState`.
    static void killState(HitState& inoutState, const HitState& written) noexcept
    {
        for (usize i = 0; i < STATE_WORDS; ++i)
        {
            inoutState.Words[i] &= ~written.Words[i];
        }
    }

    // ----- Functions -----------------------------------------------------------------------------

    [[nodiscard]] bool isHitType(uint32 type) const noexcept
    {
        return type == mScene.SurfaceHitType;
    }

    void track(uint32 symbol, Array<uint32>& inoutTracked) noexcept
    {
        if (symbol == NO_SYMBOL || symbol >= mTrackedOfSymbol.GetSize() || inoutTracked.GetSize() >= MAX_TRACKED_HITS ||
            mTrackedOfSymbol[symbol] != UNTRACKED || isHitType(getModel().Symbols[symbol].Type) == false)
        {
            return;
        }
        if (inoutTracked.TryAdd(symbol) == false)
        {
            mIsOutOfMemory = true;
            return;
        }
        mTrackedOfSymbol[symbol] = static_cast<uint32>(inoutTracked.GetSize() - 1);
    }

    void collectLocals(uint32 node, Array<uint32>& inoutTracked) noexcept
    {
        for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
        {
            if (getKind(child) == SyntaxKind::VariableDeclaration)
            {
                track(getSymbol(child), inoutTracked);
            }
            collectLocals(child, inoutTracked);
        }
    }

    void analyzeFunction(const FunctionBody& body) noexcept
    {
        Array<uint32> tracked;
        uint32 block = NO_NODE;
        uint32 hitParameter = NO_SYMBOL;
        uint32 position = 0;
        for (uint32 child = firstChild(body.Node); child != NO_NODE; child = nextSibling(child))
        {
            if (getKind(child) == SyntaxKind::Block)
            {
                block = child;
            }
            else if (getKind(child) == SyntaxKind::Parameter)
            {
                const uint32 parameter = getSymbol(child);
                track(parameter, tracked);
                if (position == 1)
                {
                    hitParameter = parameter;
                }
                ++position;
            }
        }
        if (block != NO_NODE)
        {
            collectLocals(block, tracked);
            HitState state;
            if (body.Specialization == NO_SPECIALIZATION && isCallback(body.Function) == true)
            {
                setIntact(state, getTracked(hitParameter), true);
            }
            visitStatement(block, state);
        }
        for (const uint32 symbol : tracked)
        {
            mTrackedOfSymbol[symbol] = UNTRACKED;
        }
    }

    // ----- Writes --------------------------------------------------------------------------------

    /// The variable or parameter an lvalue expression writes, or NO_SYMBOL.
    [[nodiscard]] uint32 getWrittenRoot(uint32 node) const noexcept
    {
        node = stripParentheses(node);
        while (getKind(node) == SyntaxKind::MemberExpression || getKind(node) == SyntaxKind::IndexExpression)
        {
            node = stripParentheses(firstChild(node));
        }
        return getKind(node) == SyntaxKind::Name ? getSymbol(node) : NO_SYMBOL;
    }

    /// The object a mutating method call updates, or NO_NODE.
    [[nodiscard]] uint32 getMutatedObject(uint32 call) const noexcept
    {
        if (getModel().NodeCallKinds[call] != CallKind::Method)
        {
            return NO_NODE;
        }
        const uint32 method = getSymbol(call);
        const uint32 callee = firstChild(call);
        if (method == NO_SYMBOL || getModel().Symbols[method].IsMutating == false ||
            getKind(callee) != SyntaxKind::MemberExpression)
        {
            return NO_NODE;
        }
        return firstChild(callee);
    }

    /// Mark in `inoutWritten` every tracked hit that the subtree of `node` may write.
    void collectWrites(uint32 node, HitState& inoutWritten) const noexcept
    {
        if (node == NO_NODE)
        {
            return;
        }
        switch (getKind(node))
        {
            case SyntaxKind::AssignmentStatement:
            case SyntaxKind::IncrementStatement:
                setIntact(inoutWritten, getTracked(getWrittenRoot(firstChild(node))), true);
                break;
            case SyntaxKind::VariableDeclaration:
                setIntact(inoutWritten, getTracked(getSymbol(node)), true);
                break;
            case SyntaxKind::Argument:
                if (getNode(node).Direction == ParameterDirection::Out ||
                    getNode(node).Direction == ParameterDirection::Inout)
                {
                    setIntact(inoutWritten, getTracked(getWrittenRoot(firstChild(node))), true);
                }
                break;
            case SyntaxKind::CallExpression: {
                const uint32 object = getMutatedObject(node);
                if (object != NO_NODE)
                {
                    setIntact(inoutWritten, getTracked(getWrittenRoot(object)), true);
                }
                break;
            }
            default:
                break;
        }
        for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
        {
            collectWrites(child, inoutWritten);
        }
    }

    /// True when expression `node` evaluates to an intact engine hit in `state`: a whole intact hit
    /// or the result of the engine's value producer.
    [[nodiscard]] bool isIntactValue(uint32 node, const HitState& state) const noexcept
    {
        node = stripParentheses(node);
        if (getKind(node) == SyntaxKind::Name)
        {
            return isIntact(state, getTracked(getSymbol(node)));
        }
        if (getKind(node) == SyntaxKind::CallExpression && getModel().NodeCallKinds[node] == CallKind::Function)
        {
            const EngineFunction* producerOrNull = findProducerOrNull(getSymbol(node));
            return producerOrNull != nullptr && producerOrNull->Position == NO_SYMBOL;
        }
        return false;
    }

    // ----- Statements ----------------------------------------------------------------------------

    [[nodiscard]] uint32 getInitializer(uint32 declaration) const noexcept
    {
        uint32 child = skipAttributes(firstChild(declaration));
        child = child == NO_NODE ? NO_NODE : nextSibling(child);
        while (child != NO_NODE && getKind(child) == SyntaxKind::ArraySize)
        {
            child = nextSibling(child);
        }
        return child;
    }

    void visitStatement(uint32 node, HitState& inoutState) noexcept
    {
        if (node == NO_NODE || inoutState.IsReachable == false || mIsOutOfMemory == true)
        {
            return;
        }
        switch (getKind(node))
        {
            case SyntaxKind::Block:
                for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
                {
                    visitStatement(child, inoutState);
                }
                return;
            case SyntaxKind::VariableDeclaration: {
                const uint32 initializer = getInitializer(node);
                const bool hasValue = initializer != NO_NODE && getKind(initializer) != SyntaxKind::VoidInitializer;
                if (hasValue == true)
                {
                    visitExpression(initializer, inoutState, false);
                }
                setIntact(inoutState,
                          getTracked(getSymbol(node)),
                          hasValue == true && isIntactValue(initializer, inoutState) == true);
                return;
            }
            case SyntaxKind::ExpressionStatement:
                visitExpression(firstChild(node), inoutState, false);
                return;
            case SyntaxKind::AssignmentStatement: {
                const uint32 target = firstChild(node);
                const uint32 value = nextSibling(target);
                visitExpression(target, inoutState, false);
                visitExpression(value, inoutState, false);
                const uint32 stripped = stripParentheses(target);
                const bool isWholeCopy = spell(getNode(node).Token) == "=" && getKind(stripped) == SyntaxKind::Name;
                setIntact(inoutState,
                          getTracked(getWrittenRoot(target)),
                          isWholeCopy == true && isIntactValue(value, inoutState) == true);
                return;
            }
            case SyntaxKind::IncrementStatement:
                visitExpression(firstChild(node), inoutState, false);
                setIntact(inoutState, getTracked(getWrittenRoot(firstChild(node))), false);
                return;
            case SyntaxKind::IfStatement:
                visitIf(node, inoutState);
                return;
            case SyntaxKind::ForStatement:
            case SyntaxKind::WhileStatement:
            case SyntaxKind::DoStatement:
                visitLoop(node, inoutState);
                return;
            case SyntaxKind::SwitchStatement:
                visitSwitch(node, inoutState);
                return;
            case SyntaxKind::ReturnStatement:
                visitExpression(firstChild(node), inoutState, false);
                inoutState.IsReachable = false;
                return;
            case SyntaxKind::BreakStatement:
            case SyntaxKind::ContinueStatement:
            case SyntaxKind::DiscardStatement:
                // The enclosing loop or switch continues from its entry state; see visitLoop.
                inoutState.IsReachable = false;
                return;
            default:
                return;
        }
    }

    void visitIf(uint32 node, HitState& inoutState) noexcept
    {
        const uint32 condition = skipAttributes(firstChild(node));
        const uint32 whenTrue = nextSibling(condition);
        const uint32 whenFalse = nextSibling(whenTrue);
        if (getNode(node).IsConstexpr == true)
        {
            // Only the selected branch was checked, and only it runs.
            const bool isTrue = getModel().NodeIntegerConstants[node].Value != 0;
            visitStatement(isTrue == true ? whenTrue : whenFalse, inoutState);
            return;
        }
        visitExpression(condition, inoutState, false);
        HitState trueState = inoutState;
        visitStatement(whenTrue, trueState);
        visitStatement(whenFalse, inoutState);
        joinState(inoutState, trueState);
    }

    /// A loop runs its parts from a head state in which every hit the loop may write is unknown, so
    /// no fixed point is needed: hits the loop leaves alone keep their entry value on every path, and
    /// the loop's exits, `break` and `continue` included, leave with the head state.
    void visitLoop(uint32 node, HitState& inoutState) noexcept
    {
        uint32 child = skipAttributes(firstChild(node));
        if (getKind(node) == SyntaxKind::ForStatement)
        {
            // The initializer runs once, before the loop.
            visitStatement(child, inoutState);
            child = nextSibling(child);
        }
        HitState written;
        for (uint32 part = child; part != NO_NODE; part = nextSibling(part))
        {
            collectWrites(part, written);
        }
        if (inoutState.IsReachable == false)
        {
            return;
        }
        killState(inoutState, written);
        for (uint32 part = child; part != NO_NODE; part = nextSibling(part))
        {
            HitState partState = inoutState;
            if (getKind(part) == SyntaxKind::Block || getKind(part) == SyntaxKind::Empty ||
                isStatementKind(getKind(part)) == true)
            {
                visitStatement(part, partState);
            }
            else
            {
                visitExpression(part, partState, false);
            }
        }
    }

    [[nodiscard]] static bool isStatementKind(SyntaxKind kind) noexcept
    {
        switch (kind)
        {
            case SyntaxKind::VariableDeclaration:
            case SyntaxKind::ExpressionStatement:
            case SyntaxKind::AssignmentStatement:
            case SyntaxKind::IncrementStatement:
            case SyntaxKind::IfStatement:
            case SyntaxKind::ForStatement:
            case SyntaxKind::WhileStatement:
            case SyntaxKind::DoStatement:
            case SyntaxKind::SwitchStatement:
            case SyntaxKind::BreakStatement:
            case SyntaxKind::ContinueStatement:
            case SyntaxKind::ReturnStatement:
            case SyntaxKind::DiscardStatement:
            case SyntaxKind::FallthroughStatement:
            case SyntaxKind::BarrierStatement:
                return true;
            default:
                return false;
        }
    }

    /// Each case runs from the entry state without the hits any case may write, like a loop head, so
    /// fallthrough needs no ordering; the statement after the switch continues from that state.
    void visitSwitch(uint32 node, HitState& inoutState) noexcept
    {
        const uint32 selector = skipAttributes(firstChild(node));
        visitExpression(selector, inoutState, false);
        HitState written;
        for (uint32 clause = nextSibling(selector); clause != NO_NODE; clause = nextSibling(clause))
        {
            collectWrites(clause, written);
        }
        if (inoutState.IsReachable == false)
        {
            return;
        }
        killState(inoutState, written);
        for (uint32 clause = nextSibling(selector); clause != NO_NODE; clause = nextSibling(clause))
        {
            HitState caseState = inoutState;
            uint32 statement = firstChild(clause);
            if (spell(getNode(clause).Token) == "case")
            {
                statement = nextSibling(statement);
            }
            for (; statement != NO_NODE; statement = nextSibling(statement))
            {
                visitStatement(statement, caseState);
            }
        }
    }

    // ----- Expressions ---------------------------------------------------------------------------

    /// Visit expression `node` in evaluation order. In a conditionally evaluated operand
    /// (`isConditional`), a producer's write may not happen, so it only kills the hit it writes.
    void visitExpression(uint32 node, HitState& inoutState, bool isConditional) noexcept
    {
        if (node == NO_NODE || inoutState.IsReachable == false)
        {
            return;
        }
        switch (getKind(node))
        {
            case SyntaxKind::CallExpression:
                visitCall(node, inoutState, isConditional);
                return;
            case SyntaxKind::ConditionalExpression: {
                const uint32 condition = firstChild(node);
                visitExpression(condition, inoutState, isConditional);
                for (uint32 branch = nextSibling(condition); branch != NO_NODE; branch = nextSibling(branch))
                {
                    visitExpression(branch, inoutState, true);
                }
                return;
            }
            case SyntaxKind::BinaryExpression: {
                const uint32 left = firstChild(node);
                const std::string_view operation = spell(getNode(node).Token);
                visitExpression(left, inoutState, isConditional);
                visitExpression(nextSibling(left),
                                inoutState,
                                isConditional == true || operation == "&&" || operation == "||");
                return;
            }
            default:
                for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
                {
                    visitExpression(child, inoutState, isConditional);
                }
                return;
        }
    }

    void visitCall(uint32 node, HitState& inoutState, bool isConditional) noexcept
    {
        const HitState before = inoutState;
        const uint32 callee = firstChild(node);
        visitExpression(callee, inoutState, isConditional);
        for (uint32 argument = nextSibling(callee); argument != NO_NODE; argument = nextSibling(argument))
        {
            visitExpression(firstChild(argument), inoutState, isConditional);
        }
        const CallKind kind = getModel().NodeCallKinds[node];
        const uint32 function = kind == CallKind::Function ? getSymbol(node) : NO_SYMBOL;
        const uint32 originPosition = findOriginPosition(function);
        if (originPosition != NO_SYMBOL)
        {
            checkOrigin(node, originPosition, before, inoutState);
        }
        const EngineFunction* producerOrNull = findProducerOrNull(function);
        for (uint32 argument = nextSibling(callee); argument != NO_NODE; argument = nextSibling(argument))
        {
            const ParameterDirection direction = getNode(argument).Direction;
            if (direction != ParameterDirection::Out && direction != ParameterDirection::Inout)
            {
                continue;
            }
            const uint32 value = firstChild(argument);
            const bool isProduced = producerOrNull != nullptr && isConditional == false &&
                                    direction == ParameterDirection::Out &&
                                    getModel().NodeParameters[argument] == producerOrNull->Position &&
                                    getKind(stripParentheses(value)) == SyntaxKind::Name;
            setIntact(inoutState, getTracked(getWrittenRoot(value)), isProduced);
        }
        const uint32 object = getMutatedObject(node);
        if (object != NO_NODE)
        {
            setIntact(inoutState, getTracked(getWrittenRoot(object)), false);
        }
    }

    /// Report the `originWorld` argument of an explicit-origin TestVisibility call when it reads
    /// `PositionWorld` directly from a hit intact both before the call and after its arguments.
    void checkOrigin(uint32 call, uint32 originPosition, const HitState& before, const HitState& after) noexcept
    {
        for (uint32 argument = nextSibling(firstChild(call)); argument != NO_NODE; argument = nextSibling(argument))
        {
            if (getModel().NodeParameters[argument] != originPosition)
            {
                continue;
            }
            const uint32 member = stripParentheses(firstChild(argument));
            if (getKind(member) != SyntaxKind::MemberExpression || getSymbol(member) != mScene.PositionWorld)
            {
                return;
            }
            const uint32 object = stripParentheses(firstChild(member));
            if (getKind(object) != SyntaxKind::Name)
            {
                return;
            }
            const uint32 tracked = getTracked(getSymbol(object));
            if (isIntact(before, tracked) == true && isIntact(after, tracked) == true)
            {
                report(
                    {
                        .Call = call,
                        .Argument = argument,
                        .Member = member,
                        .SurfaceHitType = mScene.SurfaceHitType,
                        .ReceiverOverload = findReceiverOverload(getSymbol(call)),
                    },
                    spell(getNode(object).Token));
            }
            return;
        }
    }

    // ----- Diagnostics ---------------------------------------------------------------------------

    /// Bytes from the first to the end of the last token of `node`, when both are spelled together in
    /// one file; zero otherwise.
    [[nodiscard]] uint32 getSpanBytes(uint32 node) const noexcept
    {
        const uint32 first = getNode(node).FirstToken;
        const uint32 last = getNode(node).LastToken;
        const Array<Token>& tokens = mInputs.Preprocessed.Tokens;
        if (first >= tokens.GetSize() || last >= tokens.GetSize())
        {
            return 0;
        }
        const Token& start = tokens[first];
        const Token& end = tokens[last];
        const bool isContiguous =
            start.IsSynthesized == false && end.IsSynthesized == false && start.ExpansionIndex == end.ExpansionIndex &&
            start.Location.FileIndex == end.Location.FileIndex && end.Location.ByteOffset >= start.Location.ByteOffset;
        return isContiguous == true ? end.Location.ByteOffset + end.SpellingSize - start.Location.ByteOffset : 0;
    }

    /// The repair of a finding. A specialized template has one meaning per instance, and an edit that
    /// suits the reported one could break another, so its body gets none.
    [[nodiscard]] DiagnosticFix makeFix(const VisibilityReceiverSite& site) const noexcept
    {
        return mModelOrNull == &mInputs.Model ? MakeVisibilityReceiverFix(mInputs, site) : DiagnosticFix{};
    }

    void report(const VisibilityReceiverSite& site, std::string_view hitName) noexcept
    {
        const uint32 token = getNode(site.Member).FirstToken;
        if (token >= mInputs.Preprocessed.Tokens.GetSize())
        {
            return;
        }
        // A specialized template reports each site once.
        if (mIsReported.IsEmpty() == true && mIsReported.TryResize(mInputs.Preprocessed.Tokens.GetSize(), 0) == false)
        {
            mIsOutOfMemory = true;
            return;
        }
        if (mIsReported[token] != 0)
        {
            return;
        }
        mIsReported[token] = 1;
        if (mRetainedCount >= MAX_RETAINED_WARNINGS ||
            mSink.GetRetainedCount() + RESERVED_DIAGNOSTICS >= MAX_DIAGNOSTICS)
        {
            mSink.CountDroppedWarning();
            return;
        }
        ++mRetainedCount;
        const Token& spelled = mInputs.Preprocessed.Tokens[token];
        SourceLocation expansion;
        if (spelled.ExpansionIndex != NO_EXPANSION &&
            spelled.ExpansionIndex < mInputs.Preprocessed.Expansions.GetSize())
        {
            expansion = mInputs.Preprocessed.Expansions[spelled.ExpansionIndex];
        }
        mSink.Report(Severity::Warning,
                     DiagnosticCode::SurfaceVisibilityOrigin,
                     spelled.Location,
                     expansion,
                     ComposeMessage("starting visibility at the raw surface position can hit the same triangle; "
                                    "pass the surface hit as 'receiver = ",
                                    hitName,
                                    "' to offset the ray, or keep an explicit origin if intended"),
                     makeFix(site),
                     getSpanBytes(site.Member));
    }

    const AnalysisInputs& mInputs;
    DiagnosticSink& mSink;
    SceneDeclarations mScene;
    Array<FunctionBody> mBodies;
    Array<SemanticModel> mSpecializedModels;
    /// Uncalled functions with the closest-hit callback contract; NO_SYMBOL entries were called.
    Array<uint32> mCallbacks;
    Array<uint32> mTrackedOfSymbol;
    /// One byte per token, allocated at the first finding.
    Array<uint8> mIsReported;
    const SemanticModel* mModelOrNull = nullptr;
    usize mRetainedCount = 0;
    bool mIsOutOfMemory = false;
};
// NOLINTEND(bugprone-easily-swappable-parameters)
} // namespace

bool AnalyzeVisibilityOrigins(const AnalysisInputs& inputs, DiagnosticSink& inoutSink) noexcept
{
    VisibilityOriginAnalyzer analyzer(inputs, inoutSink);
    return analyzer.Run();
}
} // namespace ludus::tooling::shader_language::internal
