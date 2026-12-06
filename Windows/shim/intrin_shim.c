long __attribute__((weak, used)) ShimInterlockedCompareExchange(long volatile *Dest, long Exchange, long Comparand) __asm__("_InterlockedCompareExchange");
long __attribute__((weak, used)) ShimInterlockedDecrement(long volatile *Addend) __asm__("_InterlockedDecrement");
long __attribute__((weak, used)) ShimInterlockedExchange(long volatile *Target, long Value) __asm__("_InterlockedExchange");

long ShimInterlockedCompareExchange(long volatile *Dest, long Exchange, long Comparand)
{
    __atomic_compare_exchange_n(Dest, &Comparand, Exchange, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return Comparand;
}

long ShimInterlockedDecrement(long volatile *Addend)
{
    return __atomic_sub_fetch(Addend, 1, __ATOMIC_SEQ_CST);
}

long ShimInterlockedExchange(long volatile *Target, long Value)
{
    return __atomic_exchange_n(Target, Value, __ATOMIC_SEQ_CST);
}

void __security_push_cookie(void) {}
void __security_pop_cookie(void) {}
