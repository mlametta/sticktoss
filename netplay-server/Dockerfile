# The sticktoss server as a small container: Python on Alpine Linux and one file, nothing else.
FROM python:3.13-alpine
COPY --chmod=644 sticktoss_server.py /app/sticktoss_server.py
# "nobody": the server needs no user account and writes nothing.
USER 65534:65534
# Python stops at once on SIGINT; as a container's first program it would ignore the usual SIGTERM.
STOPSIGNAL SIGINT
ENTRYPOINT ["python3", "-B", "/app/sticktoss_server.py"]
