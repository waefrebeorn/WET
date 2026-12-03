using System;

// Three opcodes that the coverage table (tools/opcode_coverage.py, against the CLR's own
// opcode.def) showed had no case in the interpreter at all: starg, clt.un and conv.r.un.
// Each line is a MEASURED answer from the reference CLR, not an expectation written by hand.
class P
{
    // `a = 7` in the middle of a method is starg.s: store into an argument slot.
    static int StoreThenSum (int a, int b, int c)
    {
        a = 7;
        b = a * 2;
        return a + b + c;
    }

    // uint -> double is conv.r.un: the top bit set must read as 4294967295, not -1.
    static double AsDouble (uint v)
    {
        return v;
    }

    // uint comparison is clt.un: 1 < 0xFFFFFFFF is true as unsigned, false as signed.
    static bool LessU (uint a, uint b)
    {
        return a < b;
    }

    static void Main ()
    {
        Console.WriteLine (StoreThenSum (1, 2, 3));
        Console.WriteLine (AsDouble (4294967295u));
        Console.WriteLine (AsDouble (1u));
        Console.WriteLine (LessU (1u, 4294967295u));
        Console.WriteLine (LessU (4294967295u, 1u));
    }
}
