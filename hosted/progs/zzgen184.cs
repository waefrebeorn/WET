using System;
using System.Collections;
using System.Collections.Generic;

public class X { }

public class Program
{
    public static int Main()
    {
        Type ilist = typeof(IList);
        Type icollection = typeof(ICollection);
        Type ienumerable = typeof(IEnumerable);
        Type gIList = typeof(IList<>);
        Type gICollection = typeof(ICollection<>);
        Type gIEnumerable = typeof(IEnumerable<>);
        Type icloneable = typeof(ICloneable);

        Hashtable ifaces = new Hashtable();
        ifaces.Add(ilist, "Missing");
        ifaces.Add(icollection, "Missing");
        ifaces.Add(ienumerable, "Missing");
        ifaces.Add(icloneable, "Missing");
        ifaces.Add(typeof(IStructuralEquatable), "Missing");
        ifaces.Add(typeof(IStructuralComparable), "Missing");
        Type[] gargs = new Type[] { typeof(X) };
        ifaces.Add(gIList.MakeGenericType(gargs), "Missing");
        ifaces.Add(gICollection.MakeGenericType(gargs), "Missing");
        ifaces.Add(gIEnumerable.MakeGenericType(gargs), "Missing");

        Type array_type = typeof(X).MakeArrayType();
        foreach (Type iface in array_type.GetInterfaces())
        {
            if (ifaces.Contains(iface))
                ifaces[iface] = "Found";
            else
            {
                Console.WriteLine("EXTRA " + iface.FullName);
                ifaces.Add(iface, "Extra");
            }
        }
        foreach (DictionaryEntry e in ifaces)
            if ((string)e.Value != "Found")
                Console.WriteLine(((string)e.Value) + " " + ((Type)e.Key).FullName);
        Console.WriteLine("done");
        return 0;
    }
}
