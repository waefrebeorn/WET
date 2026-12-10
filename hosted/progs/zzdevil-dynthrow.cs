using System;

// Devil: a dynamic site whose binder throws must unwind through the synth
// stub's EH clauses (fat clauses in the synthetic image) as a managed
// RuntimeBinderException catchable by user catch blocks.
class P {
    static void Main() {
        dynamic d = 1;
        try {
            d.NoSuchMemberXYZ();
            Console.WriteLine("no-throw");
        } catch (Microsoft.CSharp.RuntimeBinder.RuntimeBinderException e) {
            Console.WriteLine("caught-binder");
        } catch (Exception) {
            Console.WriteLine("caught-other");
        }
        Console.WriteLine(d + 1);
    }
}
