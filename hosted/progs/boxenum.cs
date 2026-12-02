using System;
using System.Collections.Generic;

// An interface implementation returns its enumerator through `box Enumerator<!0>` -- a box whose
// type is a GENERIC INSTANTIATION, named by a TypeSpec. Left untyped, that box reads as a string
// (row 0 is a string here), so MoveNext found no body and the loop never advanced.
struct S { public int i; public bool Next() { i = i + 1; return i < 3; } }
class Program
{
    static void Main()
    {
        S s = default(S);
        int n = 0;
        while (s.Next()) { Console.WriteLine("i=" + s.i); if (++n > 4) break; }
        Console.WriteLine("after=" + s.i);

        IEnumerable<int> src = new List<int> { 7, 8 };
        IEnumerator<int> e = src.GetEnumerator();
        int k = 0;
        while (e.MoveNext() && k++ < 5) Console.WriteLine("e=" + e.Current);
        Console.WriteLine("k=" + k + " type=" + e.GetType().Name);
    }
}
