#ifndef LUDUS_GGX_ALBEDO_TABLE_BINDING
#    error                                                                                                             \
        "Define LUDUS_GGX_ALBEDO_TABLE_BINDING, the slot of the GGX albedo table, before including ggx_albedo_table.slang"
#endif
LUDUS_SHADER_BINDING(LUDUS_GGX_ALBEDO_TABLE_BINDING)
StructuredBuffer<float4> LudusGgxAlbedoTable LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_GGX_ALBEDO_TABLE_BINDING);
