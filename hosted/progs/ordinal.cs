// Culture-free comparisons and sorts: integer sorts use Comparer<int>.Default (int.CompareTo),
// Array.Sort reads the array bounds, and CompareOrdinal compares UTF-16 code units. Every printed
// value is culture-free, so the desktop CLR's output is the reference.
using System;
using System.Collections.Generic;

class Program
{
    static void Print(List<int> xs, string sep)
    {
        for (int i = 0; i < xs.Count; i++)
        {
            if (i > 0) Console.Write(sep);
            Console.Write(xs[i].ToString());
        }
        Console.WriteLine();
    }

    static void Main()
    {
        var nums = new List<int> { 5, 3, 9, 1, 7 };
        nums.Sort();
        Print(nums, ",");

        int[] arr = { 42, 7, 19, 3 };
        Array.Sort(arr);
        for (int i = 0; i < arr.Length; i++)
        {
            if (i > 0) Console.Write("/");
            Console.Write(arr[i].ToString());
        }
        Console.WriteLine();

        Console.WriteLine(String.CompareOrdinal("abc", "abd").ToString());
        Console.WriteLine(String.CompareOrdinal("abc", "abc").ToString());
        Console.WriteLine(String.CompareOrdinal("b", "A").ToString());
        Console.WriteLine(StringComparer.Ordinal.Compare("zeta", "alpha").ToString());
        Console.WriteLine(StringComparer.Ordinal.Equals("abc", "abc").ToString());
    }
}
