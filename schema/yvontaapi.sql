-- Yvonta API — MariaDB schema
--
-- The 10-table model from yvonta-api-datamodel.md (appendix A),
-- simplified 2026-12-13 and decided 2026-12-14: one `users` table
-- (maintainer / clone / user), sessions, apitokens, worlds,
-- worldmembers, mapversions, purchases, creditledger, usagereports
-- and one log table. All names lowercase, no underscores, no
-- camelCase. No memories/transcripts tables: a clone's history
-- lives in Brains, not in this API.
--
-- Run as a MariaDB admin user:
--   mariadb -u root < schema/yvontaapi.sql
-- Then create the application's least-privilege user (see README).

CREATE DATABASE IF NOT EXISTS yvontaapi
  CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
USE yvontaapi;

CREATE TABLE users (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  type ENUM('maintainer','clone','user') NOT NULL DEFAULT 'user',
  name VARCHAR(128) NOT NULL,
  email VARCHAR(254) NULL,
  passwordhash VARCHAR(255) NULL,
  gender VARCHAR(32) NULL,
  birthdate DATE NULL,
  ownerid BIGINT UNSIGNED NULL,
  balancecredits BIGINT NOT NULL DEFAULT 0,
  status ENUM('active','disabled') NOT NULL DEFAULT 'active',
  roletext MEDIUMTEXT NULL,
  personavars JSON NULL,
  voiceid VARCHAR(128) NULL,
  voicesampleref VARCHAR(512) NULL,
  wombavatarid VARCHAR(64) NULL,
  avatarurl VARCHAR(512) NULL,
  wearables JSON NULL,
  consentcloud ENUM('allow','ownhardwareonly')
    NOT NULL DEFAULT 'ownhardwareonly',
  stewards JSON NULL,
  schedule JSON NULL,
  resident TINYINT(1) NOT NULL DEFAULT 0,
  worldid BIGINT UNSIGNED NULL,
  apitokenid BIGINT UNSIGNED NULL,
  userhash BINARY(32) NULL,
  userexpiresat DATETIME NULL,
  userrevokedat DATETIME NULL,
  lastseenat DATETIME NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
    ON UPDATE CURRENT_TIMESTAMP,
  deletedat DATETIME NULL,
  PRIMARY KEY (id),
  UNIQUE KEY uqemail (email),
  UNIQUE KEY uqtokenuser (apitokenid, userhash),
  KEY idxtypeowner (type, ownerid),
  KEY idxworldid (worldid),
  CONSTRAINT fkusersowner FOREIGN KEY (ownerid) REFERENCES users(id),
  CONSTRAINT chkuserlogin CHECK (
    (type = 'clone' AND email IS NULL AND passwordhash IS NULL
       AND ownerid IS NOT NULL)
    OR (type IN ('maintainer','user') AND email IS NOT NULL
       AND passwordhash IS NOT NULL AND ownerid IS NULL)),
  CONSTRAINT chkuserloginidentity CHECK (
    (apitokenid IS NULL AND userhash IS NULL)
    OR (apitokenid IS NOT NULL AND userhash IS NOT NULL
       AND type IN ('user','clone')))
) ENGINE=InnoDB;

CREATE TABLE sessions (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  userid BIGINT UNSIGNED NOT NULL,
  sessionhash BINARY(32) NOT NULL,
  expiresat DATETIME NOT NULL,
  revokedat DATETIME NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqsessionhash (sessionhash),
  KEY idxuserid (userid),
  CONSTRAINT fksessionsuser FOREIGN KEY (userid) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE apitokens (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  userid BIGINT UNSIGNED NOT NULL,
  appname VARCHAR(128) NOT NULL DEFAULT '',
  tokenhash BINARY(32) NOT NULL,
  sandbox TINYINT(1) NOT NULL DEFAULT 0,
  ratelimitperminute INT UNSIGNED NOT NULL DEFAULT 600,
  expiresat DATETIME NULL,
  revokedat DATETIME NULL,
  lastusedat DATETIME NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqtokenhash (tokenhash),
  KEY idxuserid (userid),
  CONSTRAINT fkapitokensuser FOREIGN KEY (userid) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE worlds (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  ownerid BIGINT UNSIGNED NOT NULL,
  name VARCHAR(128) NOT NULL,
  description VARCHAR(512) NULL,
  rules JSON NULL,
  renderassetref VARCHAR(512) NULL,
  public TINYINT(1) NOT NULL DEFAULT 0,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
    ON UPDATE CURRENT_TIMESTAMP,
  deletedat DATETIME NULL,
  PRIMARY KEY (id),
  KEY idxownerid (ownerid),
  CONSTRAINT fkworldsowner FOREIGN KEY (ownerid) REFERENCES users(id)
) ENGINE=InnoDB;

-- users points at apitokens/worlds, which point back at users:
-- add those two foreign keys now that both tables exist
ALTER TABLE users
  ADD CONSTRAINT fkusersapitoken
    FOREIGN KEY (apitokenid) REFERENCES apitokens(id),
  ADD CONSTRAINT fkusersworld
    FOREIGN KEY (worldid) REFERENCES worlds(id);

CREATE TABLE worldmembers (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  worldid BIGINT UNSIGNED NOT NULL,
  userid BIGINT UNSIGNED NOT NULL,
  role ENUM('editor','member','visitor','banned')
    NOT NULL DEFAULT 'member',
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqworlduser (worldid, userid),
  CONSTRAINT fkworldmembersworld
    FOREIGN KEY (worldid) REFERENCES worlds(id),
  CONSTRAINT fkworldmembersuser
    FOREIGN KEY (userid) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE mapversions (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  worldid BIGINT UNSIGNED NOT NULL,
  version INT UNSIGNED NOT NULL,
  status ENUM('draft','published','archived')
    NOT NULL DEFAULT 'draft',
  geometry JSON NOT NULL,
  geometryhash BINARY(32) NOT NULL,
  draftrevision INT UNSIGNED NOT NULL DEFAULT 1,
  createdby BIGINT UNSIGNED NOT NULL,
  publishedat DATETIME NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
    ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqworldversion (worldid, version),
  KEY idxworldstatus (worldid, status),
  CONSTRAINT fkmapversionsworld
    FOREIGN KEY (worldid) REFERENCES worlds(id),
  CONSTRAINT fkmapversionscreatedby
    FOREIGN KEY (createdby) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE purchases (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  userid BIGINT UNSIGNED NOT NULL,
  provider ENUM('mollie','stripe') NOT NULL,
  providerpaymentid VARCHAR(128) NOT NULL,
  status ENUM('pending','paid','failed','refunded','chargeback')
    NOT NULL DEFAULT 'pending',
  credits BIGINT UNSIGNED NOT NULL,
  amountcents INT UNSIGNED NOT NULL,
  vatcents INT UNSIGNED NOT NULL DEFAULT 0,
  webhookpayload JSON NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  paidat DATETIME NULL,
  PRIMARY KEY (id),
  UNIQUE KEY uqproviderpayment (provider, providerpaymentid),
  KEY idxuserid (userid),
  CONSTRAINT fkpurchasesuser FOREIGN KEY (userid) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE creditledger (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  userid BIGINT UNSIGNED NOT NULL,
  kind ENUM('purchase','grant','debit','refund','adjustment')
    NOT NULL,
  credits BIGINT NOT NULL,
  balanceafter BIGINT NOT NULL,
  apitokenid BIGINT UNSIGNED NULL,
  cloneid BIGINT UNSIGNED NULL,
  stage ENUM('stt','llm','tts','voiceclone','avatar','hosting',
    'other','embedding') NULL,
  route ENUM('cortex','cloud') NULL,
  units BIGINT UNSIGNED NULL,
  requestid VARCHAR(64) NULL,
  purchaseid BIGINT UNSIGNED NULL,
  note VARCHAR(255) NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqrequestid (requestid),
  KEY idxusercreated (userid, createdat),
  CONSTRAINT fkcreditledgeruser
    FOREIGN KEY (userid) REFERENCES users(id),
  CONSTRAINT fkcreditledgertoken
    FOREIGN KEY (apitokenid) REFERENCES apitokens(id),
  CONSTRAINT fkcreditledgerclone
    FOREIGN KEY (cloneid) REFERENCES users(id),
  CONSTRAINT fkcreditledgerpurchase
    FOREIGN KEY (purchaseid) REFERENCES purchases(id)
) ENGINE=InnoDB;

CREATE TABLE usagereports (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  requestid VARCHAR(64) NOT NULL,
  maintainerid BIGINT UNSIGNED NOT NULL,
  apitokenid BIGINT UNSIGNED NOT NULL,
  cloneid BIGINT UNSIGNED NULL,
  stage ENUM('stt','llm','tts','voiceclone','avatar','hosting',
    'other','embedding') NOT NULL,
  route ENUM('cortex','cloud') NOT NULL,
  units BIGINT UNSIGNED NOT NULL,
  creditscharged BIGINT NOT NULL,
  reportedat DATETIME NOT NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uqrequestid (requestid),
  KEY idxmaintainerid (maintainerid),
  KEY idxapitokenid (apitokenid),
  CONSTRAINT fkusagereportsmaintainer
    FOREIGN KEY (maintainerid) REFERENCES users(id),
  CONSTRAINT fkusagereportsclone
    FOREIGN KEY (cloneid) REFERENCES users(id)
) ENGINE=InnoDB;

CREATE TABLE log (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  kind ENUM('authfail','audit') NOT NULL,
  userid BIGINT UNSIGNED NULL,
  apitokenid BIGINT UNSIGNED NULL,
  action VARCHAR(64) NOT NULL,
  scopekey VARCHAR(128) NULL,
  target VARCHAR(128) NULL,
  detail JSON NULL,
  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  KEY idxkindscopecreated (kind, scopekey, createdat),
  CONSTRAINT fkloguser FOREIGN KEY (userid) REFERENCES users(id),
  CONSTRAINT fklogtoken
    FOREIGN KEY (apitokenid) REFERENCES apitokens(id)
) ENGINE=InnoDB;
