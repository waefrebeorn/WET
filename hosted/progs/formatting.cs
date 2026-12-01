using System;
using System.Collections.Generic;

class Program {
    static void Main() {
        Console.WriteLine(string.Format("{0} {1}", "a", 2));
        Console.WriteLine(string.Format("{0:D4}", 42));
        Console.WriteLine(string.Format("{0:X}", 255));
        Console.WriteLine(string.Format("{0:F2}", 3.14159));
        // N, P and C are culture formats and refuse by name -- see format_culture.cs.
        Console.WriteLine(string.Format("{0:E1}", 1234.5));
        Console.WriteLine(string.Format("{0:G3}", 1234.5));

        Console.WriteLine(int.Parse("  42 ").ToString());
        Console.WriteLine(double.Parse("2.5").ToString());
        Console.WriteLine((42).ToString("X2"));
        Console.WriteLine((-42).ToString());
        Console.WriteLine((true).ToString());
        Console.WriteLine((3.0).ToString());
        Console.WriteLine((0.1 + 0.2).ToString());
        Console.WriteLine((1e20).ToString());
        Console.WriteLine((1.0 / 3.0).ToString());

        List<string> parts = new List<string>();
        parts.Add("a"); parts.Add("b"); parts.Add("c");
        Console.WriteLine(string.Join("-", parts.ToArray()));
        Console.WriteLine(string.Concat("x", "y", "z"));
        Console.WriteLine("abc".ToUpper() + "ABC".ToLower());
        Console.WriteLine("  pad  ".Trim() + "|");
        Console.WriteLine("abcabc".Replace("b", "B"));
        Console.WriteLine("a,b,,c".Split(',').Length.ToString());
        Console.WriteLine("abc".Substring(1, 2));
        Console.WriteLine("abc".IndexOf('c').ToString() + "abc".LastIndexOf('a').ToString());
        Console.WriteLine("abc".StartsWith("ab").ToString() + "abc".EndsWith("bc").ToString());
        // string.Compare is culture-sensitive and refuses by name (queue.cs); ordinal order is
        // the culture-free answer, and it is the one a program that wants code-point order asks
        // for explicitly.
        Console.WriteLine(string.CompareOrdinal("a", "b").ToString());
        Console.WriteLine("x".PadLeft(3, '.') + "x".PadRight(3, '.') + "|");
    }
}
