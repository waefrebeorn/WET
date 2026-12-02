using System;

/* `using` over a nullable value type: there is nothing to dispose, so Dispose must NOT run -- and
 * the struct's explicit interface implementation is the one the compiler would reach. */
struct S : IDisposable
{
    public static int hit;
    void IDisposable.Dispose() { hit++; }
    public void Dispose() { throw new ApplicationException("the wrong Dispose ran"); }
}

class UsingNull
{
    static void Main()
    {
        Console.WriteLine(S.hit);
        using (new S?()) { }
        Console.WriteLine(S.hit);
        if (S.hit != 0) { Console.WriteLine("WRONG: a nullable with no value was disposed"); return; }

        var s = new S();
        using (s) { }
        Console.WriteLine(S.hit);
    }
}
