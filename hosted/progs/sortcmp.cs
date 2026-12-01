// The sort that still refuses: List<T>.Sort(IComparer<T>) names List<T> through a generic
// instantiation and List<T> declares both Sort(IComparer<T>) and Sort(Comparison<T>) with one
// parameter, so the overload cannot be chosen without resolving a per-image signature token.
using System;
using System.Collections.Generic;

class Program
{
    static void Main()
    {
        var words = new List<string> { "delta", "Alpha", "charlie", "bravo", "Echo" };
        words.Sort(StringComparer.Ordinal);
        for (int i = 0; i < words.Count; i++)
        {
            if (i > 0) Console.Write(" ");
            Console.Write(words[i]);
        }
        Console.WriteLine();
    }
}
