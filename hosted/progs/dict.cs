using System;
using System.Collections.Generic;
class Program {
    static void Main() {
        var d = new Dictionary<int, string>();
        for (int i = 0; i < 5; i++) d[i] = "v" + i.ToString();
        Console.WriteLine("count=" + d.Count.ToString());
        Console.WriteLine("d3=" + d[3]);
        Console.WriteLine("has2=" + d.ContainsKey(2).ToString());
        Console.WriteLine("has9=" + d.ContainsKey(9).ToString());
        string got;
        Console.WriteLine("try=" + d.TryGetValue(4, out got).ToString() + ":" + got);
        d[3] = "changed";
        Console.WriteLine("d3b=" + d[3]);
        int sum = 0;
        foreach (KeyValuePair<int, string> kv in d) sum += kv.Key;
        Console.WriteLine("sumkeys=" + sum.ToString());
        Console.WriteLine("remove=" + d.Remove(2).ToString() + " count=" + d.Count.ToString());
    }
}
