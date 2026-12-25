using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;

namespace QuickArc.UI;

// Win32 IDataObjectAsyncCapability ({3D8B0590-F691-11d2-8EA9-006097DF5BD4})
[ComImport]
[Guid("3D8B0590-F691-11d2-8EA9-006097DF5BD4")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IDataObjectAsyncCapability
{
    [PreserveSig] int SetAsyncMode([MarshalAs(UnmanagedType.Bool)] bool fDoOpAsync);
    [PreserveSig] int GetAsyncMode([MarshalAs(UnmanagedType.Bool)] out bool pfIsOpAsync);
    [PreserveSig] int StartOperation(IBindCtx? pbcReserved);
    [PreserveSig] int InOperation([MarshalAs(UnmanagedType.Bool)] out bool pfInAsyncOp);
    [PreserveSig] int EndOperation(int hResult, IBindCtx? pbcReserved, uint dwEffects);
}

// Native OLE async data object for drag-out to Windows Explorer without freezing Explorer UI.
public sealed class AsyncArchiveDataObject : System.Runtime.InteropServices.ComTypes.IDataObject, IDataObjectAsyncCapability
{
    private const short CF_HDROP = 15;
    private readonly Func<Task<IReadOnlyList<string>>> _extractAsyncFactory;
    private IReadOnlyList<string>? _materializedFiles;
    private bool _asyncEnabled = true;
    private bool _inOperation;
    private readonly object _sync = new();

    public AsyncArchiveDataObject(Func<Task<IReadOnlyList<string>>> extractAsyncFactory)
    {
        _extractAsyncFactory = extractAsyncFactory;
    }

    public int SetAsyncMode(bool fDoOpAsync)
    {
        _asyncEnabled = fDoOpAsync;
        return 0;
    }

    public int GetAsyncMode(out bool pfIsOpAsync)
    {
        pfIsOpAsync = _asyncEnabled;
        return 0;
    }

    public int StartOperation(IBindCtx? pbcReserved)
    {
        lock (_sync) _inOperation = true;
        return 0;
    }

    public int InOperation(out bool pfInAsyncOp)
    {
        lock (_sync) pfInAsyncOp = _inOperation;
        return 0;
    }

    public int EndOperation(int hResult, IBindCtx? pbcReserved, uint dwEffects)
    {
        lock (_sync) _inOperation = false;
        return 0;
    }

    public void GetData(ref FORMATETC format, out STGMEDIUM medium)
    {
        medium = default;
        if (format.cfFormat != CF_HDROP || (format.tymed & TYMED.TYMED_HGLOBAL) == 0)
        {
            Marshal.ThrowExceptionForHR(unchecked((int)0x80040064)); // DV_E_FORMATETC
        }

        IReadOnlyList<string> files;
        lock (_sync)
        {
            files = _materializedFiles ?? Task.Run(_extractAsyncFactory).GetAwaiter().GetResult();
            _materializedFiles = files;
        }

        medium.tymed = TYMED.TYMED_HGLOBAL;
        medium.unionmember = BuildHDropGlobal(files);
        medium.pUnkForRelease = null;
    }

    public void GetDataHere(ref FORMATETC format, ref STGMEDIUM medium) =>
        Marshal.ThrowExceptionForHR(unchecked((int)0x80004001)); // E_NOTIMPL

    public int QueryGetData(ref FORMATETC format)
    {
        if (format.cfFormat == CF_HDROP && (format.tymed & TYMED.TYMED_HGLOBAL) != 0)
            return 0; // S_OK
        return unchecked((int)0x80040064); // DV_E_FORMATETC
    }

    public int GetCanonicalFormatEtc(ref FORMATETC formatIn, out FORMATETC formatOut)
    {
        formatOut = formatIn;
        formatOut.ptd = IntPtr.Zero;
        return 0x00040130; // DATA_S_SAMEFORMATETC
    }

    public void SetData(ref FORMATETC formatIn, ref STGMEDIUM medium, bool release) { }

    public IEnumFORMATETC EnumFormatEtc(DATADIR direction)
    {
        if (direction == DATADIR.DATADIR_GET)
        {
            return new SingleFormatEnumerator(new FORMATETC
            {
                cfFormat = CF_HDROP,
                dwAspect = DVASPECT.DVASPECT_CONTENT,
                lindex = -1,
                tymed = TYMED.TYMED_HGLOBAL
            });
        }
        throw new NotImplementedException();
    }

    public int DAdvise(ref FORMATETC pFormatetc, ADVF advf, IAdviseSink adviseSink, out int connection)
    {
        connection = 0;
        return unchecked((int)0x80040003); // OLE_E_ADVISENOTSUPPORTED
    }

    public void DUnadvise(int connection) { }

    public int EnumDAdvise(out IEnumSTATDATA? enumAdvise)
    {
        enumAdvise = null;
        return unchecked((int)0x80040003);
    }

    private static IntPtr BuildHDropGlobal(IReadOnlyList<string> paths)
    {
        var sb = new StringBuilder();
        foreach (var p in paths)
        {
            if (!string.IsNullOrEmpty(p))
            {
                sb.Append(p).Append('\0');
            }
        }
        sb.Append('\0');
        byte[] pathBytes = Encoding.Unicode.GetBytes(sb.ToString());

        const int dropFilesHeaderSize = 20;
        int totalSize = dropFilesHeaderSize + pathBytes.Length;
        IntPtr hGlobal = Marshal.AllocHGlobal(totalSize);
        Marshal.WriteInt32(hGlobal, 0, dropFilesHeaderSize); // pFiles
        Marshal.WriteInt32(hGlobal, 4, 0);
        Marshal.WriteInt32(hGlobal, 8, 0);
        Marshal.WriteInt32(hGlobal, 12, 0);
        Marshal.WriteInt32(hGlobal, 16, 1); // fWide = TRUE
        Marshal.Copy(pathBytes, 0, hGlobal + dropFilesHeaderSize, pathBytes.Length);
        return hGlobal;
    }

    private sealed class SingleFormatEnumerator : IEnumFORMATETC
    {
        private readonly FORMATETC _fmt;
        private int _pos;

        public SingleFormatEnumerator(FORMATETC fmt) => _fmt = fmt;

        public int Next(int celt, FORMATETC[] rgelt, int[]? pceltFetched)
        {
            if (celt <= 0 || _pos > 0)
            {
                if (pceltFetched is { Length: > 0 }) pceltFetched[0] = 0;
                return 1; // S_FALSE
            }
            rgelt[0] = _fmt;
            _pos = 1;
            if (pceltFetched is { Length: > 0 }) pceltFetched[0] = 1;
            return celt == 1 ? 0 : 1;
        }

        public int Skip(int celt)
        {
            _pos = Math.Min(1, _pos + celt);
            return _pos < 1 ? 0 : 1;
        }

        public int Reset() { _pos = 0; return 0; }

        public void Clone(out IEnumFORMATETC newEnum) => newEnum = new SingleFormatEnumerator(_fmt) { _pos = _pos };
    }
}
