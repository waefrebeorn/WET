using System;
using System.Collections.Generic;

class Program
{
    static void Main()
    {
        var c = EqualityComparer<int>.Default;
        Console.WriteLine("h1=" + c.GetHashCode(5));
        Console.WriteLine("h2=" + c.GetHashCode(5));
        Console.WriteLine("eq=" + c.Equals(5, 5));
        Console.WriteLine("eq2=" + c.Equals(5, 6));
        var cs = EqualityComparer<string>.Default;
        Console.WriteLine("hs=" + cs.Equals("a", "a") + ":" + (cs.GetHashCode("a") == cs.GetHashCode("a")));
        var cc = Comparer<int>.Default;
        Console.WriteLine("cmp=" + cc.Compare(1, 2) + ":" + cc.Compare(2, 2) + ":" + cc.Compare(3, 2));
        Console.WriteLine("objh=" + ((object)5).GetHashCode() + ":" + (5).GetHashCode());
    }
}
