// Sorting and comparing without a culture: integer sorts use Comparer<int>.Default, whose
// Compare is int.CompareTo, and the ordinal APIs compare UTF-16 code units. Both are exact,
// so this program's output must match the desktop CLR byte for byte.
using System;
using System.Collections.Generic;

class Program
{
    static void Main()
    {
        var nums = new List<int> { 5, 3, 9, 1, 7 };
        nums.Sort();
        Console.WriteLine(string.Join(",", nums));

        int[] arr = { 42, 7, 19, 3 };
        Array.Sort(arr);
        Console.WriteLine(string.Join("/", arr));

        var words = new List<string> { "delta", "Alpha", "charlie", "bravo", "Echo" };
        words.Sort(StringComparer.Ordinal);
        Console.WriteLine(string.Join(" ", words));

        Console.WriteLine(String.CompareOrdinal("abc", "abd"));
        Console.WriteLine(String.CompareOrdinal("abc", "abc"));
        Console.WriteLine(String.CompareOrdinal("b", "A"));
        Console.WriteLine(StringComparer.Ordinal.Compare("zeta", "alpha"));
    }
}
