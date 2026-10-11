# web

web is libdesktop's HTTP client, with the prefix `web_`: requests sent to a host and waited for, a session of
asynchronous GETs, verified downloads and the sending of crash reports. It stands on base and sys
([the layers](design.md#the-layers)). Its target is `libdesktop-web`, alias `libdesktop::web`, and
`include/libdesktop/web.h` includes its four headers, any one of which a program may include alone. The network is
WinHTTP on Windows and libcurl 7.85 or later elsewhere, each system's part a
[fenced file](../../dd/docs/c.md#the-operating-system-and-fenced-files): no other file of web makes a system call or
tests for a system.

## Requests and responses

`client.h` sends one request to a host and waits for its answer.

- **A request** is a `web_request` by value: the verb, path, query, headers and body, `no_redirects`, the response and
  header limits, `timeout_ms` for each network operation, `total_timeout_ms` for the whole request, a sink and a
  cancel. Zeroed, it is a GET that follows up to ten redirects, keeps the body in the response, has no limits and takes
  the host's 30 seconds for each operation, with no bound on the whole.
- **The two timeouts.** `timeout_ms` bounds the wait for each operation - a connect, the headers, the next piece - so
  a server that trickles a byte just inside it keeps a transfer alive. `total_timeout_ms` bounds the whole request,
  counted from `web_send` or `web_async_get`, however it moves; a request past it fails as a timeout does.
- **A host** (`web_host_config`: a name, a user agent, a port and `plain_http`; https is the default) holds the
  connections to one place, shared by the threads that send to it. Making one sends nothing. A host recovers from a
  failed connection by itself, so it is never remade after an error: make it once, and destroy it only when no send
  through it is in flight, as at shutdown.
- **`web_send`** answers a packed `web_response`: the status, the last response's headers, the URL the redirects led
  to, the body, and the time to the headers and to the end. An HTTP error status is a response. Otherwise nothing is
  answered: `DD_INVALID_ARGUMENT`, with nothing sent, for a request that cannot be carried safely - a path with a space
  or a fragment, a header name that is not a token, a value with a control character, a Transfer-Encoding, a
  Content-Length that is not the body's; `DD_IO` for a transfer that failed, ended short or gave no status; `DD_LIMIT`
  for a limit the request set.
- **A sink** takes the body instead, a piece at a time - a write's failing status fails the transfer - and `finish`
  says whether it arrived whole. `web_sink_into` writes a body of known length into the caller's buffer, a longer one
  failing with `DD_TOO_SMALL`.
- **A cancel** (a `sys_cancel`) ends the transfer between pieces, wherever it waits: `DD_IO`, and
  `sys_cancel_requested` says why.
- **`web_fetch`** takes a whole URL: an http or https one, through a host made in scratch for it, or a data: URL read
  in place and answered as a server answers a GET. The fragment is left off; another scheme is `DD_INVALID_ARGUMENT`.
- **`web_data_url_parse`** reads a data: URL, **`web_form_encode`** makes a multipart/form-data body of text fields
  and at most one file part, and **`web_is_online`** answers from the system's state without waiting on the network,
  so a request can still fail after it answers true.

## Verified downloads

`download.h` fetches one file from its publisher and puts it in place only once it verifies.

- **`web_download_and_verify(download, scratch, out, &path, error)`** takes a `web_download`: the publisher's `host`,
  a `file_name` that `sys_name_is_valid` takes, served at the host's root, the `expected_signer` (read on Windows
  alone), a `folder` (empty takes the application's updates folder, from `app`), a `log` and a `cancel`. A name that
  is no file's name, or on Windows no signer, is `DD_INVALID_ARGUMENT`, and an `out` too short for the path is
  `DD_TOO_SMALL`, before anything is fetched.
- **Windows** holds the file to its Authenticode signature: the signer's simple display name must equal
  `expected_signer`, or end with a space and it, and WinVerifyTrust must accept the file with the whole chain's
  revocation checked - a revocation that cannot be checked is accepted, a revoked certificate is not. A file with no
  embedded signature, which includes one signed through a catalog, is refused.
- **Linux and macOS** ask first for `<file_name>.sha256`, in sha256sum's format: anything but a 200 whose first token
  is 64 hexadecimal digits, within 1024 bytes, is `DD_NOT_FOUND`, and the file is not asked for. The file's SHA-256
  must equal it. The digest comes through the same redirects as the file, so it shows that the file matches the host
  that served it: only Windows pins the publisher.
- **The file is staged** in the folder under a random name that keeps its extension, written through a sink, checked,
  and only then put over `<folder>/<file_name>` (`sys_path_replace`); a download that fails or is cancelled removes
  it, leaving a file of that name untouched. The staged file stays open from its first byte until it is in place,
  shared for reading and deleting alone, and the digest and the signature are read through that handle, so on Windows
  nothing can write it between the check and the replace. A failure says why in `error` and in `log`, a line each:
  `DD_IO` for a failed transfer, a status other than 200 or a refused check. A cancel answers `DD_OK` with an empty
  path.
- **Cancelling.** A download of tens of megabytes holds its worker for as long as it takes, so a caller that offers
  to stop it passes a `cancel` and signals it from the stop; the download then ends wherever it waits.
- **`web_updates_folder`** gives the updates folder alone, made if it is missing: `%LOCALAPPDATA%\<name>\updates` on
  Windows, `$XDG_CACHE_HOME` or `~/.cache` then `<stem>/updates` on Linux, and `~/Library/Caches/<stem>/updates` on
  macOS. `web_file_verify_sha256` holds a local file to a known digest: a mismatch is `DD_MALFORMED`.

## Crash sending

sys writes the reports ([crash capture](sys.md#crash-capture)); `crash.h` reads them at a later start, decides each
one's fate, and sends or removes it. It never writes one.

- **What a run says of itself.** `web_crash_run_text` writes the lines an application starts its report text with -
  its release, its build and whether it reports - and `web_crash_read_run` reads them back. `web_crash_decide` gives a
  report's fate from them and a `web_crash_policy` (the run may report, the user allows it, a network is up):
  `WEB_CRASH_SEND`, `WEB_CRASH_REMOVE` or `WEB_CRASH_KEEP`. A report nobody may send is removed by any run.
- **Reading.** `web_crash_read_pending(folder, stem, scratch, alloc, &reports, error)` reads the newest
  `WEB_CRASH_MAX_REPORTS` (16), as many as sys keeps. One that cannot be read is removed, or it would be listed at
  every start; a read refused memory stops with `DD_NO_MEMORY`.
- **Sending.** `web_crash_send(reports, policy, destination, &sent, error)` goes newest first, posting each report to
  `/crash` on the destination's host as a form under `<product> CRASH report` with one zip: the report's shareable text,
  the minidump where it fits `max_upload_bytes` (10 MiB unless set), and the crashed run's log where it is the
  destination's `previous_log` and its last write falls from five seconds before that run started to 25 seconds after
  the crash. A report the host refuses is removed; one it did not take - the transfer failed, the host could not be
  reached, 408, 429 or a redirect, which is not followed - is kept, with every report after it, for the next start. It
  makes network calls, so a worker runs it.
- **Cancelling.** The destination's `cancel`, where one is given, ends the post under way within a moment and starts no
  other: the reports not yet sent are kept, and `DD_OK` answers. An application requests it as it closes, so that a slow
  host does not hold the exit for the post's five minutes.
- **One instance at a time.** Sending holds sys's instance lock `<stem>.crash-reports`; where another instance holds
  it, nothing is sent and `DD_OK` answers. Spaces become underscores in the lock only. A resulting lock name too long
  or containing anything but letters, digits, '.', '_' and '-' is `DD_INVALID_ARGUMENT`.
- **The destination** also carries the system's version (empty takes `sys_os_version`), an optional `deflate` -
  without it the zip's files are stored - a `transport` that stands in for the network in tests, a `log`, and the
  `alloc` the sending grows through, which is required.

## Memory and results

web keeps [design.md's table](design.md#memory), in [memory.md's shapes](../../dd/docs/memory.md#results): nothing in
it allocates but through an allocator or an arena its caller passes.

- **Instances.** A host and a session are each [one block](../../dd/docs/memory.md#instances-one-block), aligned to 8
  and kept while it lives: `web_host_size`, `web_host_init` and `web_host_fini`, or `web_host_create` and
  `web_host_destroy` with an allocator; the session's five calls are named the same.
- **Packed.** A response goes into the pack's buffer, else from its allocator, else `DD_TOO_SMALL` with the size
  needed; `WEB_RESPONSE_MAGIC` and `WEB_RESPONSE_VERSION` check a copy, which holds no pointer and may be kept. Crash
  reports read back are sys's packed reports, a block each, which `web_crash_reports_free` gives back.
- **Bounded.** A data: URL's bytes, a form's body, a run's crash lines, the updates folder and a download's path go
  into the caller's slice, measured first: a slice too short is `DD_TOO_SMALL` with nothing written, and the length
  needed where the call answers one.
- **Scratch.** The caller's arena holds a request's draft - the headers, and the body unless a sink takes it - a
  fetch's host, a download's host and digest and the crash listing, and is restored before the call returns.
- **Grown.** An asynchronous request's copies - its URL, its headers, a data: URL's bytes - grow in 4096-byte chunks
  through `web_async_config.alloc`, which must outlive the session, and go back when the request is released. Crash
  sending builds each report's zip and message in an arena over the destination's `alloc`, with no temporary file.

## Asynchronous requests

`async.h`'s session makes GETs on a worker thread of its own, `http session`, with room for `config.requests` of them
at once (1 to 1024). [threads.md](../../dd/docs/threads.md#callbacks) sets the rules a callback keeps, and
[design.md](design.md#threads) names the thread.

- **Starting.** `web_async_get(session, url, options, callbacks, &id, error)` takes the options' headers, limits and
  timeout; a body, path, query, sink or verb other than GET is `DD_INVALID_ARGUMENT`, and no free slot is `DD_LIMIT`.
  It reserves a slot under the session's lock, copies the callbacks table, the URL and the headers into it, queues it
  and wakes the worker. The id holds a generation above the slot's number, so an ended request's id names nothing.
- **Who owns what.** Once `web_async_get` returns, the request is the session's: the caller's URL, options and table
  may go. The caller keeps `callbacks.ctx`, and what it points to, until `released`, which every request that
  `web_async_get` accepted is given last, once, whether it completed, failed or was cancelled: nothing of the session
  uses ctx after it, so a cancelled request's context is freed there. A caller without `released` keeps ctx until
  `web_async_stop` or `web_async_session_fini` returns. The body is never gathered: a `data` callback's bytes last for
  that call.
- **The callbacks** come in order: `url` once, `headers` once (the status, the type, the length and the final
  Content-Range, empty when absent or ambiguous), `data` for each piece, then `complete`; or `error`, alone or after
  any of those, which also reports a URL that is not http or https with a host, a data: URL that cannot be read and a
  request the backend cannot start; then `released`, always. One request's callbacks never overlap. They run on the
  worker, which answers data: URLs itself, or for a network transfer on Windows on WinHTTP's threads - never on the
  caller's thread or in a UI - so a window application [posts](../../dd/docs/threads.md#posting) what they carry to its
  own mailbox.
- **Callbacks are short.** On Windows different requests' callbacks run at once, on WinHTTP's threads; under libcurl
  every request's callbacks run in turn on the one worker, so a `data` callback that decodes or writes holds up every
  other transfer. A callback copies or posts what it is given and returns; code tested on Windows must not rely on
  either order. The worker's passes visit only the slots up to the highest in use, so their cost follows the requests
  in flight rather than `config.requests`.
- **Cancelling.** `web_async_cancel` marks the request, tells the backend and returns: after that no callback but
  `released` starts, except one the session was already entering, and one running or being entered may finish. A
  caller therefore treats a late callback as harmless and frees ctx in `released`. An id that names nothing is ignored.
  WinHTTP's handle-closing callback releases the request on Windows, and the worker elsewhere, freeing its copies and
  calling `released`.
- **Stopping.** `web_async_stop` cancels every request in flight and, off the worker, returns once each is released
  and none of their callbacks is running or to come. On the worker it only cancels, and a callback must not call it:
  on Windows the wait needs WinHTTP's threads free. The session takes requests again afterwards.
  `web_async_session_fini` refuses new requests with `DD_CANCELLED`, cancels those in flight, then joins the worker and
  closes the backend. Do not call it from a callback or use the session after finalizing it.

## The two backends

| | Windows: WinHTTP | Linux and macOS: libcurl |
| --- | --- | --- |
| `web_send` | WinHTTP's asynchronous mode: each operation is waited for until its deadline, the wait woken every 100 ms for a cancel | an easy handle on a multi handle, driven in a loop that wakes at the deadline, at libcurl's next timer or every 100 ms; a host keeps up to 4 idle easy handles |
| The session | WinHTTP calls back on its own threads; the worker ends an operation past its deadline | the worker drives one multi handle and calls back from it, ending a transfer past its deadline |
| The deadline | each operation's own, so the time a callback or a sink takes is never counted; never past the request's total | pushed on each time the transfer moves, never past the request's total; libcurl's connect timeout and a 1 byte/s low-speed limit apply too |
| Redirects | `web_send`: WinHTTP's default policy, which refuses https to http; the session: always, except https to http | up to 10, and from an https host to https alone |
| TLS | 1.2 or later, with 1.3 and HTTP/2 where the Windows SDK has them | 1.2 or later, the peer and its name checked against the system's authorities |
| Proxy | the system's, found automatically | the environment's, none for this machine |
| `web_is_online` | WinINet's connected state | an interface that is up, running, not the loopback and has a routable address; online where the interfaces cannot be listed |

On both, the session asks for compressed answers and inflates them, and `web_send` gives a body as it came. Beyond
these fenced files web reaches the system through sys alone: files, folders and the environment, random bytes for a
staged file's name, the crash reports, the instance lock and the system's version, and threads, mutexes, events,
atomics, the monotonic clock and `sys_cancel_requested`.

## Tests

`libdesktop_web_tests` (CTest `libdesktop-web`, labels `libdesktop-web` and `headless`) is C on `tests/dd_test.h`,
linking `libdesktop::web` and `libdesktop::sys` alone, with `src/web` on its include path for the SHA-256 checks. Its
suites are `web.client`, `web.async`, `web.crash`, `web.download` and `web.platform`: on Windows the signature
refusals, against a program Windows ships with its signature embedded, and on Linux and macOS a wrong digest, a host
with no digest and the interface check. Run one suite with `.\build\debug\libdesktop_web_tests.exe "web.async.*"`,
and the program with `ctest --preset debug -L libdesktop-web`.

- **Nothing leaves the machine.** A scripted server (`tests/web/web_server.c`) answers on 127.0.0.1 from a thread per
  connection, over sockets in a fenced file each (`web_socket_win.c`, `web_socket_posix.c`), sending each answer in
  pieces, each after its own delay.
- **Files** are made in the run's own folder through `sys_test_temp_main` ([sys's tests](sys.md#tests)); on Linux the
  crash reports' instance locks are made there too, under an `XDG_RUNTIME_DIR` the run sets.
- **Allocation.** The runner's allocator is wrapped in a lock, since the server's and the session's threads allocate
  too, and `dd_test_refuse_each` ([testing.md](../../dd/docs/testing.md#allocation)) refuses each allocation in turn
  in making a host and a session, sending, fetching, downloading, and reading and sending crash reports.
- **Gated cases.** The case that makes a folder in the user's cache folder runs only with `LD_TEST_USER_FOLDERS` set,
  and the slow-consumer case on Windows alone, where a callback's time never counts against its transfer.

## Where this lives

- `include/libdesktop/web.h` and `include/libdesktop/web/`: `client.h`, `async.h`, `download.h` and `crash.h`, each
  compiling alone as C and as C++.
- `src/web/`: `web_internal.h`, the host and session blocks and what a backend fills in; `web_client.c`, requests,
  URLs, hosts, responses, fetch, data: URLs, forms and the online check; `web_async.c`, the session, its slots and the
  worker; `web_download.c`, with `web_digest.c` for SHA-256; and `web_crash.c`.
- The fenced files, which `cmake/web.cmake` picks by `LIBDESKTOP_BACKEND`: on Windows `web_winhttp.c`,
  `web_online_win.c` and `web_download_win.c`, linking WinHTTP, WinINet, WinTrust and Crypt32; elsewhere
  `web_libcurl.c` - the one file that includes `<curl/curl.h>` - `web_online_posix.c`, `web_download_posix.c`, and
  `web_cache_root_linux.c` or `web_cache_root_macos.c`.
- `cmake/web.cmake` makes the target, and `cmake/web_tests.cmake` the tests, from `tests/web/`.
