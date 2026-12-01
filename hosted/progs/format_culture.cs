using System;

class Program
{
    // The three standard numeric formats this interpreter refuses: N inserts the culture's group
    // separator, P multiplies by 100 and appends '%', C prints the currency symbol. All three are
    // culture objects this runtime does not have, so each is refused BY NAME rather than answered
    // invariantly -- an invariant answer would disagree with the en-US process the gate compares
    // against ("$12.50" against "¤12.50" for C2).
    static void Main()
    {
        Console.WriteLine(string.Format("{0:N1}", 1234.5));
        Console.WriteLine(string.Format("{0:P0}", 0.25));
        Console.WriteLine(string.Format("{0:C2}", 12.5));
    }
}
