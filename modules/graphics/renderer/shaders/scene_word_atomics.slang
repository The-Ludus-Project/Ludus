/// Atomically update a component of a writable graph word and return its prior value.
/// The caller checks the word index and supplies a component in [0, 4).
void CompareExchangeGraphWord(RWStructuredBuffer<uint4> words,
                              uint index,
                              uint component,
                              uint expected,
                              uint value,
                              out uint outPrevious)
{
    InterlockedCompareExchange(words[index][component], expected, value, outPrevious);
}

void AddGraphWord(RWStructuredBuffer<uint4> words, uint index, uint component, uint value, out uint outPrevious)
{
    InterlockedAdd(words[index][component], value, outPrevious);
}
