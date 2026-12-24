#ifndef LUDUS_LTC_TABLE_BINDING
#    error                                                                                                             \
        "Define LUDUS_LTC_TABLE_BINDING, the slot of the renderer's LTC table buffer, before including ltc_table.slang"
#endif
LUDUS_SHADER_BINDING(LUDUS_LTC_TABLE_BINDING)
StructuredBuffer<float4> LudusLtcTable LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_LTC_TABLE_BINDING);
