using System;
using System.Collections.Generic;

class Program
{
    static void Main()
    {
        var counts = new Dictionary<string, int>();
        counts["a"] = 1;
        counts["b"] = 2;
        counts["a"] = counts["a"] + 10;
        Console.WriteLine("count=" + counts.Count);
        Console.WriteLine("a=" + counts["a"]);
        Console.WriteLine("hasb=" + counts.ContainsKey("b"));
        Console.WriteLine("hasc=" + counts.ContainsKey("c"));

        int got;
        Console.WriteLine("try=" + counts.TryGetValue("b", out got) + ":" + got);

        var names = new List<string>();
        names.Add("z");
        names.Add("m");
        names.Add("a");
        Console.WriteLine("n=" + names.Count);
        Console.WriteLine("idx=" + names.IndexOf("m"));
        // List<string>.Sort() compares with Comparer<string>.Default, which is the culture's
        // collation; an explicit ordinal comparison is the culture-free order.
        names.Sort(string.CompareOrdinal);
        Console.WriteLine(string.Join(",", names.ToArray()));
        names.Remove("m");
        Console.WriteLine(string.Join(",", names.ToArray()));

        var pairs = new List<KeyValuePair<string, int>>();
        foreach (var kv in counts)
        {
            pairs.Add(kv);
        }
        pairs.Sort((x, y) => string.CompareOrdinal(x.Key, y.Key));
        foreach (var kv in pairs)
        {
            Console.WriteLine(kv.Key + "=" + kv.Value);
        }

        var q = new Queue<int>();
        q.Enqueue(1);
        q.Enqueue(2);
        Console.WriteLine("peek=" + q.Peek() + " deq=" + q.Dequeue() + " n=" + q.Count);

        var s = new Stack<int>();
        s.Push(1);
        s.Push(2);
        Console.WriteLine("pop=" + s.Pop() + " peek=" + s.Peek());
    }
}
