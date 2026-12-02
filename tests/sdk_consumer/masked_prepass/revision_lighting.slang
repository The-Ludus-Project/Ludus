float3 SelectPatchChannels(in float3 color)
{
    return color.grb;
}

DeferredLightingOutput LightingMain(in DeferredVarying value)
{
    DeferredLightingOutput output = ResolveDeferredLighting(value);
    output.Color.rgb = SelectPatchChannels(output.Color.rgb);
    return output;
}
