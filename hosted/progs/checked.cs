using System;

class Program
{
    // checked/unchecked is a property of the IL opcode, not of the expression: add.ovf, mul.ovf,
    // sub.ovf and the conv.ovf.* family trap, and an unchecked block emits the plain opcodes.
    static void Main()
    {
        int big = int.MaxValue;
        try
        {
            Console.WriteLine(checked(big + 1));
        }
        catch (OverflowException)
        {
            Console.WriteLine("add.ovf");
        }
        unchecked
        {
            Console.WriteLine(big + 1);
        }
        try
        {
            Console.WriteLine(checked(big * big));
        }
        catch (OverflowException)
        {
            Console.WriteLine("mul.ovf");
        }
        try
        {
            int min = int.MinValue;
            Console.WriteLine(checked(-min));
        }
        catch (OverflowException)
        {
            Console.WriteLine("neg.ovf");
        }
        try
        {
            long huge = long.MaxValue;
            int narrowed = checked((int)huge);
            Console.WriteLine(narrowed);
        }
        catch (OverflowException)
        {
            Console.WriteLine("conv.ovf.i4");
        }
        try
        {
            int threehundred = 300;
            Console.WriteLine(checked((byte)threehundred));
        }
        catch (OverflowException)
        {
            Console.WriteLine("conv.ovf.u1");
        }
        try
        {
            int seventyk = 70000;
            Console.WriteLine(checked((ushort)seventyk));
        }
        catch (OverflowException)
        {
            Console.WriteLine("conv.ovf.u2");
        }
        double tooBig = 1e30;
        try
        {
            Console.WriteLine(checked((int)tooBig));
        }
        catch (OverflowException)
        {
            Console.WriteLine("conv.ovf.i4.un");
        }
        try
        {
            int minusone = -1;
            Console.WriteLine(checked((uint)minusone));
        }
        catch (OverflowException)
        {
            Console.WriteLine("conv.ovf.u4");
        }
        Console.WriteLine(unchecked((byte)300));
        Console.WriteLine(checked((byte)255));
        int? maybe = null;
        Console.WriteLine(maybe ?? -1);
        Console.WriteLine(((int?)7) ?? -1);
    }
}
