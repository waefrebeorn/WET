using System;
using System.Collections;
using System.Collections.Generic;

// The array enumerator's contract, as measured on the reference CLR
// (tools/probe-array-enumerator.cs): Current before MoveNext throws, the last element is still
// current, MoveNext past the end answers false, Reset returns to before-start, an empty array
// yields nothing. Any of these answered differently is a wrong value, not a refusal.
class Program
{
    static int fail = 0;
    static void Eq(string what, object got, object want)
    {
        if (!Equals(got, want)) { Console.WriteLine(what + ": got " + got + " want " + want); fail = 1; }
    }
    static int Main()
    {
        int[] a = { 10, 20, 30 };
        IEnumerator<int> e = ((IEnumerable<int>)a).GetEnumerator();

        int threw = 0;
        try { int v = e.Current; } catch (InvalidOperationException) { threw = 1; }
        Eq("Current before MoveNext", threw, 1);

        Eq("MoveNext #1", e.MoveNext(), true);
        Eq("Current #1", e.Current, 10);
        Eq("MoveNext #2", e.MoveNext(), true);
        Eq("Current #2", e.Current, 20);
        Eq("MoveNext #3", e.MoveNext(), true);
        Eq("Current #3", e.Current, 30);
        Eq("MoveNext past end", e.MoveNext(), false);

        threw = 0;
        try { int v = e.Current; } catch (InvalidOperationException) { threw = 1; }
        Eq("Current past end", threw, 1);

        e.Reset();
        threw = 0;
        try { int v = e.Current; } catch (InvalidOperationException) { threw = 1; }
        Eq("Current after Reset", threw, 1);
        Eq("MoveNext after Reset", e.MoveNext(), true);
        Eq("Current after Reset+Move", e.Current, 10);

        IEnumerator<int> none = ((IEnumerable<int>)new int[0]).GetEnumerator();
        Eq("empty MoveNext", none.MoveNext(), false);

        int sum = 0;
        foreach (int v in ((IEnumerable<int>)a)) sum += v;
        Eq("sum via interface", sum, 60);

        Console.WriteLine(fail == 0 ? "OK" : "FAIL");
        return fail;
    }
}