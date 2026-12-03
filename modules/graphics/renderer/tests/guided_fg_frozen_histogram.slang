// Only the test's copied guide pass includes this histogram. Path assignment and
// flux evaluation still run in the template's TracePhotons callback.
#define LUDUS_FG_USE_FROZEN_TEST_GUIDE 1
float GetFgFrozenTestProbability(uint cell)
{
    static const uint LOW_SCORE_CELL = 14;
    static const float FIRST_CELL_WEIGHT = 25;
    static const float SECOND_CELL_WEIGHT = 13;
    static const float WEIGHT_SUM = 64;
    float weight = 2;
    if (cell == 0)
        weight = FIRST_CELL_WEIGHT;
    if (cell == 1)
        weight = SECOND_CELL_WEIGHT;
    if (cell == LOW_SCORE_CELL)
        weight = 0;
    return weight / WEIGHT_SUM;
}
