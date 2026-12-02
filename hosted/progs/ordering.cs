using System;
using System.Collections.Generic;
using System.Linq;

// Sorting is `Comparer<int>.Compare`, which runs `constrained. !0; callvirt CompareTo` inside a
// generic type whose OWN instantiation is not in flight -- only the method's ntarg is. The cell's
// own kind is what names the layout then, and a primitive's layout is exact.
class Program
{
    static void Main()
    {
        var l = new List<int> { 5, 3, 9, 1, 7 };
        var asc = l.OrderBy(x => x).ToList();
        var desc = l.OrderByDescending(x => x).ToList();
        Console.WriteLine("asc=[" + string.Join("-", asc) + "]");
        Console.WriteLine("desc=[" + string.Join("-", desc) + "]");
        Console.WriteLine("first=" + l.OrderByDescending(x => x).First());

        var names = new List<string> { "pear", "apple", "fig" };
        Console.WriteLine("names=[" + string.Join("-", names.OrderBy(s => s).ToArray()) + "]");
    }
}
