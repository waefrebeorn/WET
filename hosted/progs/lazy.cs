using System;
using System.Collections.Generic;

class Program
{
    static List<int> Trace = new List<int>();

    static int Step(int x)
    {
        Trace.Add(x);
        return x * 2;
    }

    static void Main()
    {
        // Not `async`: this program is about the ORDER of a chain of calls with side effects, and
        // a lazily evaluated one is the case a syntactically plain program can pin down.
        Func<int, int> pipeline = x => Step(x) + Step(x + 1);
        Console.WriteLine("r=" + pipeline(3));
        Console.WriteLine("trace=" + string.Join(",", Trace.ToArray()));

        Func<int, int> once = null;
        Console.WriteLine("null=" + (once == null).ToString());
    }
}
