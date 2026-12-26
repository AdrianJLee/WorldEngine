ARG PYTHON_IMAGE=python:3.12-slim-bookworm
FROM ${PYTHON_IMAGE}
WORKDIR /srv/online
COPY WorldOnline.py ./
USER 65532:65532
EXPOSE 8080
STOPSIGNAL SIGTERM
# Dial the local socket only. Verify the deployed certificate using its DNS
# name as SNI, with SSL_CERT_FILE available for a private certificate authority.
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s --retries=3 \
  CMD ["python", "-I", "-B", "-c", "import http.client,json,os,ssl,sys; c=http.client.HTTPConnection('127.0.0.1',8080,timeout=3); c.connect(); c.sock=ssl.create_default_context().wrap_socket(c.sock,server_hostname=os.environ['WLD_ONLINE_HEALTH_NAME']); c.request('GET','/health'); r=c.getresponse(); sys.exit(0 if r.status==200 and json.load(r).get('ok') is True else 1)"]
ENTRYPOINT ["python", "-I", "-B", "-u", "WorldOnline.py"]
CMD ["--host", "0.0.0.0", "--port", "8080", "--cert", "/run/secrets/online.crt", "--key", "/run/secrets/online.key"]
