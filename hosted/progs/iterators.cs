using System;
using System.Collections.Generic;

static class Gen {
    public static IEnumerable<int> Count(int n) {
        for (int i = 0; i < n; i++) yield return i * i;
    }

    public static IEnumerable<string> Words() {
        yield return "alpha";
        yield return "bravo";
    }
}

class Program {
    static void Main() {
        int sum = 0;
        foreach (int v in Gen.Count(5)) sum += v;
        Console.WriteLine("sum=" + sum.ToString());

        string all = "";
        foreach (string w in Gen.Words()) all += w + ";";
        Console.WriteLine("words=" + all);

        foreach (int v in Gen.Count(3)) { Console.WriteLine("v=" + v.ToString()); break; }

        List<int> xs = new List<int>();
        foreach (int v in Gen.Count(4)) xs.Add(v);
        Console.WriteLine("count=" + xs.Count.ToString() + " last=" + xs[3].ToString());
    }
}
