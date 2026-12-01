using System;
using System.Collections.Generic;

class Program
{
    // String methods that are pure managed IL over a char buffer: splitting, joining, trimming,
    // padding, searching. None of them needs a culture, and all of them agree with the CLR or the
    // gate says which one does not.
    static void Main()
    {
        string s = "  alpha,bravo,,charlie  ";
        string[] parts = s.Split(',');
        Console.WriteLine(parts.Length);
        Console.WriteLine("[" + parts[0] + "]");
        Console.WriteLine("[" + parts[2] + "]");
        Console.WriteLine(string.Join("|", parts));
        Console.WriteLine(s.Trim());
        Console.WriteLine(s.Trim().Length);
        Console.WriteLine("[" + "7".PadLeft(4, '0') + "]");
        Console.WriteLine("[" + "7".PadRight(4, '.') + "]");
        Console.WriteLine("alpha bravo".IndexOf(' '));
        Console.WriteLine("alpha bravo".Substring(6));
        Console.WriteLine("alpha bravo".Substring(0, 5).ToUpper());
        Console.WriteLine("ALPHA".ToLower());
        Console.WriteLine("alpha".StartsWith("al"));
        Console.WriteLine("alpha".EndsWith("ha"));
        Console.WriteLine("alpha".Replace("ph", "F"));
        Console.WriteLine("a-b-c".Split('-').Length);
        Console.WriteLine(string.Concat("x", 1, true));
        Console.WriteLine(string.IsNullOrEmpty(""));
        Console.WriteLine("abc".IndexOf("c"));
        Console.WriteLine("abc".Contains("b"));
        var list = new List<string>(new string[] { "b", "a", "c" });
        list.Sort();
        Console.WriteLine(string.Join("", list));
        // Ordinal, not Compare: the culture-sensitive overloads reach CompareInfo through
        // Thread.CurrentThread, which this runtime has no model of yet.
        Console.WriteLine(string.CompareOrdinal("a", "b") < 0);
        Console.WriteLine("hello"[1]);
        Console.WriteLine("abc".Equals("abc"));
    }
}
