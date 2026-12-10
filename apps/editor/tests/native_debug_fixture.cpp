[[gnu::noinline]] int Observe(int input)
{
    return input + 1;
}
volatile int initial = 41;
int main()
{
    int amount = initial;
    int unused = amount + 100;
    ++amount;
    int observed = Observe(amount);
    return observed == 43 ? 0 : 1;
}
