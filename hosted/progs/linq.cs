using System;
using System.Collections.Generic;

class Program
{
    static int Apply(Func<int, int> f, int v) { return f(v); }

    static void Main()
    {
        Func<int, int> sq = x => x * x;
        Console.WriteLine(Apply(sq, 7).ToString());
        Console.WriteLine(sq(5).ToString());

        Action<string> say = s => Console.WriteLine("say:" + s);
        say("hi");

        var nums = new List<int> { 1, 2, 3, 4, 5 };
        var evens = new List<int>();
        foreach (int n in nums) if (n % 2 == 0) evens.Add(n);
        Console.WriteLine("evens=" + evens.Count + " first=" + evens[0]);

        int sum = 0;
        nums.ForEach(n => sum += n);
        Console.WriteLine("sum=" + sum);

        nums.Sort((x, y) => y - x);
        Console.WriteLine(string.Join(",", nums.ToArray()));

        Predicate<int> big = n => n > 3;
        Console.WriteLine("find=" + nums.Find(big));

        var cache = new Dictionary<int, string>();
        Func<int, string> lookup = n =>
        {
            string s;
            if (!cache.TryGetValue(n, out s))
            {
                s = "#" + (n * 2);
                cache[n] = s;
            }
            return s;
        };
        Console.WriteLine(lookup(3) + lookup(3) + lookup(4));
        Console.WriteLine("cached=" + cache.Count);
    }
}
