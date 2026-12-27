// SPDX-License-Identifier: Apache-2.0
import Foundation
import Darwin

/// Bounded subprocess I/O shared by connection checks and assistant registration.
/// Call from a worker. poll waits for bytes or the deadline, including an open, silent pipe.
public enum ProcessRunner {
    public struct Result {
        public let output: Data
        public let status: Int32
        public let timedOut: Bool
    }

    public static func run(executable: URL, arguments: [String], environment: [String: String]? = nil,
                           input: Data? = nil, timeout: TimeInterval,
                           complete: ((Data) -> Bool)? = nil) throws -> Result {
        let process = Process(), output = Pipe(), stdin = Pipe()
        process.executableURL = executable
        process.arguments = arguments
        process.environment = environment
        process.standardOutput = output
        process.standardError = output
        process.standardInput = input == nil ? FileHandle.nullDevice : stdin.fileHandleForReading
        try process.run()
        try? output.fileHandleForWriting.close()
        try? stdin.fileHandleForReading.close()
        defer {
            try? stdin.fileHandleForWriting.close()
            if process.isRunning {
                process.terminate()
                let grace = ProcessInfo.processInfo.systemUptime + 0.2
                while process.isRunning && ProcessInfo.processInfo.systemUptime < grace { usleep(10000) }
                if process.isRunning { kill(process.processIdentifier, SIGKILL) }
            }
            process.waitUntilExit()
            try? output.fileHandleForReading.close()
        }
        let deadline = ProcessInfo.processInfo.systemUptime + max(0, timeout)
        var data = Data(), bytes = [UInt8](repeating: 0, count: 8192)
        let writeFD = stdin.fileHandleForWriting.fileDescriptor
        if input != nil {
            guard fcntl(writeFD, F_SETFL, O_NONBLOCK) != -1 else { throw POSIXError(.EIO) }
            guard fcntl(writeFD, F_SETNOSIGPIPE, 1) != -1 else { throw POSIXError(.EIO) }
        }
        var sent = 0
        var fds = [pollfd(fd: output.fileHandleForReading.fileDescriptor, events: Int16(POLLIN), revents: 0),
                   pollfd(fd: -1, events: Int16(POLLOUT), revents: 0)]
        while true {
            let remaining = deadline - ProcessInfo.processInfo.systemUptime
            if remaining <= 0 { return Result(output: data, status: -1, timedOut: true) }
            fds[1].fd = sent < (input?.count ?? 0) ? writeFD : -1
            let ready = poll(&fds, 2, Int32(min(remaining * 1000, 100)))
            if ready < 0 {
                if errno == EINTR { continue }
                throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
            }
            if fds[1].revents != 0, let input {
                let count = input.withUnsafeBytes { write(writeFD, $0.baseAddress!.advanced(by: sent), input.count - sent) }
                if count > 0 { sent += count }
                else if count < 0 && errno != EINTR && errno != EAGAIN {
                    throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
                }
            }
            if fds[0].revents != 0 {
                let count = read(fds[0].fd, &bytes, bytes.count)
                if count < 0 {
                    if errno == EINTR { continue }
                    throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
                }
                if count == 0 { break }
                data.append(contentsOf: bytes.prefix(count))
                if data.count > 16 * 1024 * 1024 { throw CocoaError(.fileReadTooLarge) }
                if complete?(data) == true { return Result(output: data, status: 0, timedOut: false) }
            } else if ready == 0 && !process.isRunning { break }
        }
        // EOF need not mean process exit. Keep the same deadline for its final status.
        while process.isRunning {
            if ProcessInfo.processInfo.systemUptime >= deadline { return Result(output: data, status: -1, timedOut: true) }
            usleep(10000)
        }
        return Result(output: data, status: process.terminationStatus, timedOut: false)
    }
}
