using System;
using System.Collections.Generic;
using System.Linq;

// The whole LINQ surface here is generic methods on a non-generic class, called through
// substituted signatures -- and the iterator they build is a STRUCT that travels as a boxed
// IEnumerator<T>. Both facts had to be right before a single line of this ran.
class Program
{
    static void Main()
    {
        var l = new List<int> { 1, 2, 3, 4 };
        var s = l.Where(x => x > 1).Select(x => x * x).ToList();
        Console.WriteLine("sel=[" + string.Join("-", s) + "]");
        Console.WriteLine("sum=" + l.Sum() + " max=" + l.Max() + " avg=" + l.Average());
        Console.WriteLine("any=" + l.Any(x => x > 3) + " all=" + l.All(x => x > 0));
        Console.WriteLine("count=" + l.Count(x => x % 2 == 0));

        IEnumerable<int> src = l;
        IEnumerator<int> e = src.GetEnumerator();
        int k = 0;
        while (e.MoveNext() && k++ < 9) Console.Write(e.Current + (k < 4 ? "," : "\n"));
        Console.WriteLine("k=" + k);
    }
}
