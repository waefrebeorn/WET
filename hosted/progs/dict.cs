using System;
using System.Collections.Generic;

class Program
{
    static void Main()
    {
        var m = new Dictionary<int, string>();
        Console.WriteLine("empty=" + m.Count);
        m[5] = "five";
        Console.WriteLine("after add Count=" + m.Count + " has=" + m.ContainsKey(5));
        m[3] = "three";
        m[9] = "nine";
        Console.WriteLine("Count=" + m.Count);
        Console.WriteLine("get5=" + m[5]);
        string v9;
        bool got9 = m.TryGetValue(9, out v9);
        Console.WriteLine("try9=" + got9 + ":" + v9);
        Console.WriteLine("miss=" + m.ContainsKey(4));
        m[5] = "FIVE";
        Console.WriteLine("updated=" + m[5] + " Count=" + m.Count);

        var s = new Dictionary<string, int>();
        s["alpha"] = 1;
        s["bravo"] = 2;
        Console.WriteLine("s=" + s.Count + " alpha=" + s["alpha"] + " bravo=" + s["bravo"]);

        int total = 0;
        foreach (var kv in m) total += kv.Value.Length;
        Console.WriteLine("total=" + total);

        var keys = new List<int>(m.Keys);
        keys.Sort();
        Console.WriteLine("keys=" + string.Join(",", keys.ToArray()));
    }
}
