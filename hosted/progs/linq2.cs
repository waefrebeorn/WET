using System;
using System.Collections.Generic;

class Program
{
    static bool IsEven(int n) { return n % 2 == 0; }

    static void Main()
    {
        var nums = new List<int> { 5, 3, 8, 1, 9, 2 };

        var evens = new List<int>();
        foreach (int n in nums) if (IsEven(n)) evens.Add(n);
        Console.WriteLine("evens=" + string.Join(",", evens.ToArray()));

        var doubled = new List<int>();
        foreach (int n in nums) doubled.Add(n * 2);
        Console.WriteLine("doubled=" + string.Join(",", doubled.ToArray()));

        var sorted = new List<int>(nums);
        sorted.Sort((x, y) => x - y);
        Console.WriteLine("asc=" + string.Join(",", sorted.ToArray()));

        int total = 0, count = 0;
        foreach (int n in nums) { total += n; count++; }
        Console.WriteLine("sum=" + total + " n=" + count + " avg2=" + (total * 2 / count));

        var byValue = new Dictionary<int, string>();
        for (int i = 0; i < nums.Count; i++) byValue[nums[i]] = "v" + nums[i];
        Console.WriteLine("keys=" + byValue.Count + " first=" + byValue[5]);

        var found = -1;
        foreach (int n in nums) if (n > 4 && found < 0) found = n;
        Console.WriteLine("found=" + found);

        int max = nums[0];
        foreach (int n in nums) if (n > max) max = n;
        Console.WriteLine("max=" + max);
    }
}
