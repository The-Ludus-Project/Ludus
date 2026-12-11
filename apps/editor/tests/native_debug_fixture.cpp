[[gnu::noinline]] int Observe(int input)
{
    return input + 1;
}
volatile int initial = 41;
[[gnu::noinline]] int Evaluate(int amount)
{
    int unused = amount + 100;
    ++amount;
    int observed = Observe(amount);
    return observed;
}
int main()
{
    const int first = Evaluate(initial);
    const int second = Evaluate(initial + 5);
    return first == 43 && second == 48 ? 0 : 1;
}
